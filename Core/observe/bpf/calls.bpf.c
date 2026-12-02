// SPDX-License-Identifier: GPL-2.0
// optum-observe's calls layer (--calls): which function of a program called which, counted in the
// kernel, no tracer in the process. The plateau loop's ground truth (docs/observer-architecture.md,
// layer 3); the port of the bpftrace probes Core/observe/lang/*/…_calls.bt. Languages so far:
//
//   Python  CPython 3.12 run with PYTHONPERFSUPPORT=1 (every call goes through
//           _PyEval_EvalFrameDefault): at each frame evaluation, the new frame's code and its caller's
//           (the thread's current frame), counted by (caller, its instruction offset, callee, the
//           type a constructor builds, whether the frame is starting); each code object named once
//   Node    node --jitless (V8's interpreter only): every JavaScript call enters
//           Builtins_InterpreterEntryTrampoline, with the function called in rdi; the caller is the
//           function of the nearest JavaScript frame with bytecode below (a builtin's frame, forEach
//           calling a callback, is walked past). Counted by (process, caller's SharedFunctionInfo,
//           callee's), named by the adapter from V8's code log
//
// Scope: process names and cgroups, as the other layers; and a command's process tree (optum-observe
// ... -- CMD), followed through fork.
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>

#include "calls_config.h"

char LICENSE[] SEC("license") = "GPL";

#define COMM_LEN 16

const volatile struct calls_config cfg = {};

struct {
  __uint(type, BPF_MAP_TYPE_RINGBUF);
  __uint(max_entries, 16 * 1024 * 1024);
} calls_events SEC(".maps");

struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 256);
  __type(key, char[COMM_LEN]);
  __type(value, __u8);
} calls_scope_comm SEC(".maps");
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 256);
  __type(key, __u64);
  __type(value, __u8);
} calls_scope_cgroup SEC(".maps");
// A command's processes (and threads), by id: the command, then whatever it forks.
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 65536);
  __type(key, __u32);
  __type(value, __u8);
} calls_scope_pid SEC(".maps");

// Python: the calls, counted.
struct py_call {
  __u64 pcode;
  __s64 offset;  // the caller's instruction, in bytes from its code's first
  __u64 code;
  __u64 tp;      // a constructor's type (its self's, or the class for __new__), else 0
  __s32 pline, line;
  __u32 start;   // 1: the frame is starting (not a generator resuming)
  __u32 pad;
};
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 2000000);
  __type(key, struct py_call);
  __type(value, __u64);
} py_calls SEC(".maps");

// Node: each build's offsets, and the calls counted.
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __uint(max_entries, CALLS_JS_BUILDS);
  __type(key, __u32);
  __type(value, struct calls_js_build);
} calls_js_builds SEC(".maps");
struct js_call {
  __u64 caller, callee;
  __u32 pid, pad;
};
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 2000000);
  __type(key, struct js_call);
  __type(value, __u64);
} js_calls SEC(".maps");

// Code objects (address, first line) and types (address, name's address) already named.
struct name_key {
  __u64 a, b;
};
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 1000000);
  __type(key, struct name_key);
  __type(value, __u8);
} calls_named SEC(".maps");

// Counters: 0 events dropped (ring full), 1 calls counted, 2 calls not counted (the map full).
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __uint(max_entries, 4);
  __type(key, __u32);
  __type(value, __u64);
} calls_stats SEC(".maps");

enum { E_PY_CODE = 1, E_PY_TYPE = 2 };
#define FILE_LEN 160
#define QUAL_LEN 128

struct py_code_event {
  __u32 kind, flags;
  __u64 code;
  __s32 line, pad;
  char file[FILE_LEN];
  char qual[QUAL_LEN];
};
struct py_type_event {
  __u32 kind, pad;
  __u64 tp;
  char name[QUAL_LEN];
};

static __always_inline void count(__u32 i) {
  __u64* v = bpf_map_lookup_elem(&calls_stats, &i);
  if (v) __sync_fetch_and_add(v, 1);
}

static __always_inline int in_scope(void) {
  __u32 pid = bpf_get_current_pid_tgid() >> 32;
  if (bpf_map_lookup_elem(&calls_scope_pid, &pid)) return 1;
  char comm[COMM_LEN] = {};
  bpf_get_current_comm(&comm, sizeof(comm));
  if (bpf_map_lookup_elem(&calls_scope_comm, &comm)) return 1;
  __u64 cg = bpf_get_current_cgroup_id();
  return bpf_map_lookup_elem(&calls_scope_cgroup, &cg) != 0;
}

static __always_inline __u64 rd(__u64 addr) {
  __u64 v = 0;
  bpf_probe_read_user(&v, sizeof(v), (const void*)addr);
  return v;
}
static __always_inline __s32 rd32(__u64 addr) {
  __s32 v = 0;
  bpf_probe_read_user(&v, sizeof(v), (const void*)addr);
  return v;
}

// A command's tree: a child of a process in scope is in scope.
SEC("tp_btf/sched_process_fork")
int BPF_PROG(calls_fork, struct task_struct* parent, struct task_struct* child) {
  __u32 ppid = BPF_CORE_READ(parent, tgid);
  if (!bpf_map_lookup_elem(&calls_scope_pid, &ppid)) return 0;
  __u32 cpid = BPF_CORE_READ(child, tgid);
  __u8 one = 1;
  bpf_map_update_elem(&calls_scope_pid, &cpid, &one, BPF_ANY);
  return 0;
}

// ---------------------------------------------------------------------------------------- Python

static __always_inline void py_name(__u64 code, __s32 line) {
  struct name_key k = {.a = code, .b = (__u64)(__u32)line};
  if (bpf_map_lookup_elem(&calls_named, &k)) return;
  struct py_code_event* e = bpf_ringbuf_reserve(&calls_events, sizeof(*e), 0);
  if (!e) {
    count(0);
    return;
  }
  __u8 one = 1;
  bpf_map_update_elem(&calls_named, &k, &one, BPF_ANY);
  e->kind = E_PY_CODE;
  e->code = code;
  e->line = line;
  e->pad = 0;
  e->flags = (__u32)rd32(code + cfg.py_code_flags);
  e->file[0] = e->qual[0] = 0;
  bpf_probe_read_user_str(e->file, FILE_LEN, (const void*)(rd(code + cfg.py_code_filename) + cfg.py_unicode_data));
  bpf_probe_read_user_str(e->qual, QUAL_LEN, (const void*)(rd(code + cfg.py_code_qualname) + cfg.py_unicode_data));
  bpf_ringbuf_submit(e, 0);
}

// A type's name: its qualified name for a class defined in Python (a heap type's ht_qualname, which a
// renamed class keeps), else tp_name. Named again when the address holds another type (a class made
// per call can reuse a freed one's address): keyed by the name's address too.
static __always_inline void py_type(__u64 tp) {
  int heap = (rd(tp + cfg.py_type_flags) & 0x200) != 0;
  __u64 name = heap ? rd(tp + cfg.py_heaptype_qualname) + cfg.py_unicode_data : rd(tp + cfg.py_type_name);
  struct name_key k = {.a = tp, .b = name};
  if (bpf_map_lookup_elem(&calls_named, &k)) return;
  struct py_type_event* e = bpf_ringbuf_reserve(&calls_events, sizeof(*e), 0);
  if (!e) {
    count(0);
    return;
  }
  __u8 one = 1;
  bpf_map_update_elem(&calls_named, &k, &one, BPF_ANY);
  e->kind = E_PY_TYPE;
  e->pad = 0;
  e->tp = tp;
  e->name[0] = 0;
  bpf_probe_read_user_str(e->name, QUAL_LEN, (const void*)name);
  bpf_ringbuf_submit(e, 0);
}

SEC("uprobe")
int BPF_UPROBE(py_eval, void* tstate, void* frame) {
  if (!in_scope()) return 0;
  __u64 f = (__u64)frame;
  __u64 code = rd(f + cfg.py_frame_code);
  // The caller: the thread's current frame (not frame->previous, set only once evaluation starts).
  // Through C (sorted(key=f)) it is the Python frame that called the C function.
  __u64 prev = rd(rd((__u64)tstate + cfg.py_tstate_cframe) + cfg.py_cframe_current);
  if (!prev || !code) return 0;
  __u64 pcode = rd(prev + cfg.py_frame_code);
  if (!pcode) return 0;
  __s32 line = rd32(code + cfg.py_code_firstlineno), pline = rd32(pcode + cfg.py_code_firstlineno);
  py_name(code, line);
  py_name(pcode, pline);
  // A constructor (co_name "__init__", or "__new__" with its terminating NUL, compared as 8 bytes):
  // the type being built, by its first argument (self's type, or the class for __new__). Other calls
  // key on no object: keying every call by self would fill the map with one key per object.
  __u64 nm = rd(code + cfg.py_code_name), word = rd(nm + cfg.py_unicode_data), len = rd(nm + cfg.py_unicode_length);
  __u64 first = rd(f + cfg.py_frame_localsplus), tp = 0;
  if (first && len == 8 && word == 0x5f5f74696e695f5fULL) tp = rd(first + cfg.py_object_type);
  else if (first && len == 7 && word == 0x005f5f77656e5f5fULL) tp = first;
  if (tp) py_type(tp);
  // A frame starting (its instruction pointer just before its first instruction), or a generator or
  // coroutine resuming: the call in the source is the one that makes the generator.
  struct py_call k = {.pcode = pcode,
                      .offset = (__s64)(rd(prev + cfg.py_frame_prev_instr) - (pcode + cfg.py_code_adaptive)),
                      .code = code,
                      .tp = tp,
                      .pline = pline,
                      .line = line,
                      .start = rd(f + cfg.py_frame_prev_instr) == code + cfg.py_code_adaptive - 2,
                      .pad = 0};
  __u64* n = bpf_map_lookup_elem(&py_calls, &k);
  if (n) {
    __sync_fetch_and_add(n, 1);
  } else {
    __u64 one = 1;
    if (bpf_map_update_elem(&py_calls, &k, &one, BPF_NOEXIST) != 0) {
      n = bpf_map_lookup_elem(&py_calls, &k);  // another CPU added it meanwhile; else the map is full
      if (n) __sync_fetch_and_add(n, 1);
      else {
        count(2);
        return 0;
      }
    }
  }
  count(1);
  return 0;
}

// ------------------------------------------------------------------------------------------- Node

SEC("uprobe")
int js_call(struct pt_regs* ctx) {
  if (!in_scope()) return 0;
  __u32 b = (__u32)bpf_get_attach_cookie(ctx);
  struct calls_js_build* o = bpf_map_lookup_elem(&calls_js_builds, &b);
  if (!o) return 0;
  __u64 sfi = rd(PT_REGS_PARM1(ctx) - o->tag + o->shared);
  __u64 fp = PT_REGS_FP(ctx), caller = 0;
  // The nearest frame of a function of the program: a JavaScript frame (its context slot a Context, a
  // heap object: low bit set; a builtin's or stub's holds a frame-type marker, a Smi) whose function
  // has bytecode (function_data a heap object; V8's own functions hold a Smi, the builtin's number).
  for (int i = 0; i < 8; i++) {
    if (!fp) break;
    if (rd(fp + o->fp_context) & 1) {
      __u64 s = rd(rd(fp + o->fp_function) - o->tag + o->shared);
      if (rd(s - o->tag + o->function_data) & 1) {
        caller = s;
        break;
      }
    }
    fp = rd(fp);
  }
  struct js_call k = {.caller = caller, .callee = sfi, .pid = bpf_get_current_pid_tgid() >> 32, .pad = 0};
  __u64* n = bpf_map_lookup_elem(&js_calls, &k);
  if (n) {
    __sync_fetch_and_add(n, 1);
  } else {
    __u64 one = 1;
    if (bpf_map_update_elem(&js_calls, &k, &one, BPF_NOEXIST) != 0) {
      n = bpf_map_lookup_elem(&js_calls, &k);
      if (n) __sync_fetch_and_add(n, 1);
      else {
        count(2);
        return 0;
      }
    }
  }
  count(1);
  return 0;
}
