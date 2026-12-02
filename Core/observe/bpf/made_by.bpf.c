// SPDX-License-Identifier: GPL-2.0
// optum-observe's made-by layer (docs/observer-architecture.md, layer 2): at each socket write that
// starts an HTTP request, an HTTP response, a Postgres message or a MySQL command, the stack of the
// program's own language at that moment, and the connection's two ends. Loaded only with --made-by.
// The port of Core/observe/made_by/made_by.bt (bpftrace) into the C++ observer; the languages so far:
//
//   Python  the thread state, recorded at each frame evaluation (_PyEval_EvalFrameDefault; run with
//           PYTHONPERFSUPPORT=1 so it is called per frame), gives the current frame and those below it;
//           each code object is named once (its qualified name and file)
//   PHP     mod_php's executor globals (EG(current_execute_data), found at each request's
//           php_request_startup): the call frames, user functions only; without opcache a request's
//           functions are freed at its end, so each frame carries the request's number in its top 16
//           bits, and names are kept per process, request and function
//   TLS     OpenSSL's SSL_write and SSL_write_ex (the system's libssl, Node's own): the plaintext, with
//           the stack as for a socket write; the next write of ciphertext on that thread, to a
//           connected IPv4 socket, gives the record's descriptor and connection (made_by.tls)
//   asyncio each BaseEventLoop.call_soon made by create_task: the creator's stack, keyed by the new
//           task's contextvars Context, which is the thread's context whenever the task runs
//   native  any other process (Go, C, C++, Rust): the frame-pointer walk's return addresses, named
//           by the loader from the binary's symbols and debug information (made_by.cpp, --native);
//           Go's TLS at crypto/tls.(*Conn).Write (its register ABI: the buffer in rbx, the length in
//           rcx), the ciphertext's write linked as for OpenSSL
//   Go HTTP net/http's client writes each request from its connection's own goroutine (writeLoop),
//           with none of the caller's frames: the stack on the caller's goroutine (at
//           persistConn.roundTrip) is kept by the *Request, and the write that (*Request).write
//           makes next on its thread carries that request as its ctx
//   Node    the frame-pointer walk, frames whose function has bytecode (SharedFunctionInfos, named by
//           the converter from V8's code log), from the innermost JavaScript-to-C++ entry still live
//           (else rbp): V8's own frames always chain, the C++ below may not (Alpine's musl build)
//           Also the stack where each socket's libuv handle is made (HandleWrap's constructor, inside
//           http.request()), at each URL parse (fetch's synchronous start), and at each uv_ref of a
//           connected handle (a keep-alive socket handed to a new request); connect names the handle.
//
// Offsets come from the loader (struct config), per runtime version, never compiled in.
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>

char LICENSE[] SEC("license") = "GPL";

#define COMM_LEN 16
#define BYTES 160   // the start of each write: a request line and its first headers, a statement
#define FRAMES 24   // frames kept per stack (Node's own streams and fetch are ten deep under the program's)
#define WALK 40     // frames looked at per stack (Python's perf trampoline adds shim frames)
#define NAME_LEN 128
#define FILE_LEN 256

enum mb_kind { MB_WRITE = 1, MB_CONNECT = 2, MB_NAME = 3, MB_STACK = 4, MB_TLS = 5 };
enum mb_at { AT_HANDLE = 1, AT_URL = 2, AT_REF = 3, AT_TASK = 4, AT_GO_REQUEST = 5 };
enum mb_lang { L_NONE = 0, L_PY = 1, L_JS = 2, L_PHP = 3, L_NATIVE = 4 };

struct mb_write {
  __u32 kind, lang, pid, tid;
  __u64 ns, fd, ctx;           // ctx: Python's running contextvars Context (asyncio's task)
  __u32 la, ra;                // local and remote IPv4 address, as the kernel keeps them
  __u16 lp, rp;                // local and remote port
  __u32 nframes, nbytes;
  __u32 build, tls;            // the runtime build's index (PHP, Node), its probes' cookie; 1: SSL_write's plaintext
  __u64 frames[FRAMES];
  __u8 bytes[BYTES];
};

struct mb_connect {
  __u32 kind, lang, pid, tid;
  __u64 ns, fd, handle;        // handle: Node's libuv handle being connected (uv_tcp_connect), or 0
  __u32 addr;
  __u16 port, pad;
  __u32 nframes, pad2;
  __u64 frames[FRAMES];
};

// A TLS record's connection (its ciphertext's write), or its failure (SSL_write wrote nothing: Node
// calls it before the handshake is done, and again after).
struct mb_tls {
  __u32 kind, pid;
  __u64 ns, fd;                // ns: the record's
  __u32 la, ra;
  __u16 lp, rp;
  __u32 failed;
};

// A stack recorded away from a write (enum mb_at), keyed by what joins it to one later.
struct mb_stack {
  __u32 kind, lang, pid, tid;
  __u64 ns, key;
  __u32 at, nframes;
  __u64 frames[FRAMES];
};

struct mb_name {
  __u32 kind, lang, pid, pad;
  __u64 addr;
  char name[NAME_LEN];
  char scope[NAME_LEN];        // PHP: the function's class
  char file[FILE_LEN];
};

// The runtimes' offsets, from the loader (made_by.cpp).
#include "made_by_config.h"
const volatile struct config cfg = {};

struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __uint(max_entries, JS_BUILDS);
  __type(key, __u32);
  __type(value, struct js_build);
} js_builds SEC(".maps");

// Node: each process's build (the cookie of the first of its uprobes to fire), each thread's live
// JavaScript-to-C++ entries, handles being connected and handles connected.
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 16384);
  __type(key, __u32);
  __type(value, __u32);
} js_pid_build SEC(".maps");

#define ENTRIES 8
struct js_entries {
  __u32 n, pad;
  __u64 sp[ENTRIES], fp[ENTRIES], ret[ENTRIES];
};
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 65536);
  __type(key, __u64);
  __type(value, struct js_entries);
} js_entry SEC(".maps");
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 65536);
  __type(key, __u64);
  __type(value, __u64);
} js_connecting SEC(".maps");
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 262144);
  __type(key, __u64);
  __type(value, __u8);
} js_connected SEC(".maps");

struct {
  __uint(type, BPF_MAP_TYPE_RINGBUF);
  __uint(max_entries, 16 * 1024 * 1024);
} mb_events SEC(".maps");

// The scope, as layer 1's (the loader fills both the same way): process names and cgroups.
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 256);
  __type(key, char[COMM_LEN]);
  __type(value, __u8);
} mb_scope_comm SEC(".maps");
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 256);
  __type(key, __u64);
  __type(value, __u8);
} mb_scope_cgroup SEC(".maps");

// Python: each thread's state (pid_tgid -> PyThreadState*).
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 65536);
  __type(key, __u64);
  __type(value, __u64);
} py_tstate SEC(".maps");

// Functions already named, per process (a code object; PHP: a function with its request's number).
struct name_key {
  __u64 pid, addr;
};
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 262144);
  __type(key, struct name_key);
  __type(value, __u8);
} named SEC(".maps");

// TLS: the record waiting for its ciphertext's write, and the one whose SSL_write hasn't returned.
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 65536);
  __type(key, __u64);
  __type(value, __u64);
} ssl_pend SEC(".maps");
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 65536);
  __type(key, __u64);
  __type(value, __u64);
} ssl_cur SEC(".maps");

// Go: the *Request each thread is writing ((*Request).write), for the request write that follows.
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 65536);
  __type(key, __u64);
  __type(value, __u64);
} go_req SEC(".maps");

// asyncio: per code object, 1 when it is the one looked for, 2 when not.
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 262144);
  __type(key, __u64);
  __type(value, __u8);
} py_is_call_soon SEC(".maps");
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 262144);
  __type(key, __u64);
  __type(value, __u8);
} py_is_create_task SEC(".maps");

struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __uint(max_entries, PHP_BUILDS);
  __type(key, __u32);
  __type(value, struct php_build);
} php_builds SEC(".maps");

// PHP: each process's EG(current_execute_data) address, build and request count.
struct php_proc {
  __u64 eg;
  __u32 build, req;
};
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 16384);
  __type(key, __u32);
  __type(value, struct php_proc);
} php_pid SEC(".maps");

// Counters: 0 events dropped (ring full), 1 records, 2 stacks walked, 3 names emitted.
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __uint(max_entries, 8);
  __type(key, __u32);
  __type(value, __u64);
} mb_stats SEC(".maps");

static __always_inline void count(__u32 i) {
  __u64* v = bpf_map_lookup_elem(&mb_stats, &i);
  if (v) __sync_fetch_and_add(v, 1);
}

static __always_inline int in_scope(void) {
  char comm[COMM_LEN] = {};
  bpf_get_current_comm(&comm, sizeof(comm));
  if (bpf_map_lookup_elem(&mb_scope_comm, &comm)) return 1;
  __u64 cg = bpf_get_current_cgroup_id();
  if (bpf_map_lookup_elem(&mb_scope_cgroup, &cg)) return 1;
  return 0;
}

static __always_inline __u64 rd(__u64 addr) {
  __u64 v = 0;
  bpf_probe_read_user(&v, sizeof(v), (const void*)addr);
  return v;
}

// ---------------------------------------------------------------------------------------- Python

// Whether a code object's qualified name is want (len bytes, its terminating zero included); cached.
static __always_inline int py_named(void* cache, __u64 code, const char* want, int len) {
  __u8* c = bpf_map_lookup_elem(cache, &code);
  if (c) return *c == 1;
  char got[32] = {};
  bpf_probe_read_user_str(got, sizeof(got), (const void*)(rd(code + cfg.py_code_qualname) + cfg.py_unicode_data));
  __u8 v = 1;
  for (int i = 0; i < 32; i++) {
    if (i >= len) break;
    if (got[i] != want[i]) {
      v = 2;
      break;
    }
  }
  bpf_map_update_elem(cache, &code, &v, BPF_ANY);
  return v == 1;
}

static __always_inline void record_stack(struct pt_regs* ctx, __u32 at, __u64 key);

SEC("uprobe")
int BPF_UPROBE(py_eval, void* tstate, void* frame) {
  if (!in_scope()) return 0;
  __u64 id = bpf_get_current_pid_tgid();
  __u64 ts = (__u64)tstate;
  bpf_map_update_elem(&py_tstate, &id, &ts, BPF_ANY);
  // asyncio: every task starts with loop.call_soon(its first step, context=its context), called (from
  // C) by create_task while the frame that asked for the task is still the thread's current one.
  __u64 code = rd((__u64)frame + cfg.py_frame_code);
  if (!code || !py_named(&py_is_call_soon, code, "BaseEventLoop.call_soon", 24)) return 0;
  __u64 caller = rd(rd(ts + cfg.py_tstate_cframe) + cfg.py_cframe_current);
  __u64 ccode = caller ? rd(caller + cfg.py_frame_code) : 0;
  if (!ccode || !py_named(&py_is_create_task, ccode, "BaseEventLoop.create_task", 26)) return 0;
  record_stack(ctx, AT_TASK, rd((__u64)frame + cfg.py_call_soon_context));
  return 0;
}

static __always_inline void py_name(__u32 pid, __u64 code) {
  struct name_key k = {.pid = pid, .addr = code};
  if (bpf_map_lookup_elem(&named, &k)) return;
  struct mb_name* n = bpf_ringbuf_reserve(&mb_events, sizeof(*n), 0);
  if (!n) {
    count(0);
    return;
  }
  __u8 one = 1;
  bpf_map_update_elem(&named, &k, &one, BPF_ANY);
  n->kind = MB_NAME;
  n->lang = L_PY;
  n->pid = pid;
  n->pad = 0;
  n->addr = code;
  n->name[0] = n->scope[0] = n->file[0] = 0;
  bpf_probe_read_user_str(n->name, NAME_LEN, (const void*)(rd(code + cfg.py_code_qualname) + cfg.py_unicode_data));
  bpf_probe_read_user_str(n->file, FILE_LEN, (const void*)(rd(code + cfg.py_code_filename) + cfg.py_unicode_data));
  bpf_ringbuf_submit(n, 0);
  count(3);
}

// A stack is walked into this per-CPU scratch space, then copied into its record: the walk runs as a
// bpf_loop callback (verified once, whatever its length), never inside a ring buffer reservation.
struct scratch {
  __u64 frames[FRAMES];
};
struct {
  __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
  __uint(max_entries, 1);
  __type(key, __u32);
  __type(value, struct scratch);
} mb_scratch SEC(".maps");

struct walk {
  __u64 fr;
  __u32 pid, n;
};

// One Python frame: kept unless it is the perf trampoline's shim (owned by the C stack, owner 3).
static long py_step(__u32 i, struct walk* w) {
  if (!w->fr || w->n >= FRAMES) return 1;
  __u32 z = 0;
  struct scratch* s = bpf_map_lookup_elem(&mb_scratch, &z);
  if (!s) return 1;
  __u8 owner = 0;
  bpf_probe_read_user(&owner, sizeof(owner), (const void*)(w->fr + cfg.py_frame_owner));
  if (owner != 3) {
    __u64 code = rd(w->fr + cfg.py_frame_code);
    if (code) {
      __u32 n = w->n;
      if (n < FRAMES) s->frames[n] = code;
      py_name(w->pid, code);
      w->n = n + 1;
    }
  }
  w->fr = rd(w->fr + cfg.py_frame_prev);
  return 0;
}

struct pwalk {
  __u64 ed;
  __u32 pid, n, b, q;
};

static __always_inline void php_name(struct php_build* o, __u32 pid, __u64 fn, __u64 v) {
  struct name_key k = {.pid = pid, .addr = v};
  if (bpf_map_lookup_elem(&named, &k)) return;
  struct mb_name* n = bpf_ringbuf_reserve(&mb_events, sizeof(*n), 0);
  if (!n) {
    count(0);
    return;
  }
  __u8 one = 1;
  bpf_map_update_elem(&named, &k, &one, BPF_ANY);
  n->kind = MB_NAME;
  n->lang = L_PHP;
  n->pid = pid;
  n->pad = 0;
  n->addr = v;
  n->name[0] = n->scope[0] = n->file[0] = 0;
  __u64 nm = rd(fn + o->fn_name), sc = rd(fn + o->fn_scope);
  if (nm) bpf_probe_read_user_str(n->name, NAME_LEN, (const void*)(nm + o->str_val));
  else __builtin_memcpy(n->name, "{main}", 7);
  if (sc) bpf_probe_read_user_str(n->scope, NAME_LEN, (const void*)(rd(sc + o->ce_name) + o->str_val));
  bpf_probe_read_user_str(n->file, FILE_LEN, (const void*)(rd(fn + o->fn_filename) + o->str_val));
  bpf_ringbuf_submit(n, 0);
  count(3);
}

// One PHP call frame: kept when its function is a user function (internal ones, such as mysqli's,
// are PHP's own C), recorded with the request's number in its top 16 bits.
static long php_step(__u32 i, struct pwalk* w) {
  if (!w->ed || w->n >= FRAMES) return 1;
  __u32 b = w->b, z = 0;
  struct php_build* o = bpf_map_lookup_elem(&php_builds, &b);
  struct scratch* s = bpf_map_lookup_elem(&mb_scratch, &z);
  if (!o || !s) return 1;
  __u64 fn = rd(w->ed + o->ed_func);
  if (fn) {
    __u8 type = 0;
    bpf_probe_read_user(&type, sizeof(type), (const void*)(fn + o->fn_type));
    if (type == o->user_function) {
      __u64 v = fn | ((__u64)w->q << 48);
      __u32 n = w->n;
      if (n < FRAMES) s->frames[n] = v;
      php_name(o, w->pid, fn, v);
      w->n = n + 1;
    }
  }
  w->ed = rd(w->ed + o->ed_prev);
  return 0;
}

struct jwalk {
  __u64 fp;
  __u32 n, b;
};

// One frame of the frame-pointer walk: kept when it is a JavaScript frame (its context slot a tagged
// object, not a frame-type marker) whose function has bytecode.
static long js_step(__u32 i, struct jwalk* w) {
  if (!w->fp || w->n >= FRAMES) return 1;
  __u32 b = w->b;
  struct js_build* o = bpf_map_lookup_elem(&js_builds, &b);
  __u32 z = 0;
  struct scratch* s = bpf_map_lookup_elem(&mb_scratch, &z);
  if (!o || !s) return 1;
  if (rd(w->fp + o->fp_context) & 1) {
    __u64 sfi = rd(rd(w->fp + o->fp_function) - o->tag + o->shared);
    if (sfi && (rd(sfi - o->tag + o->function_data) & 1)) {
      __u32 n = w->n;
      if (n < FRAMES) s->frames[n] = sfi;
      w->n = n + 1;
    }
  }
  w->fp = rd(w->fp);
  return 0;
}

// The current thread's stack in its own language, into the scratch space, innermost first; *lang
// says which. fp and sp: the user's registers where the program stopped. Returns how many frames.
struct who {
  __u64 ctx;
  __u32 lang, build;
  __u32 entry, pad;  // in: stopped at a function's first instruction (a uprobe): its return address on top of the stack
};

struct nwalk {
  __u64 fp;
  __u32 n, pad;
};

// One native frame: the return address above the frame pointer, then the caller's frame. A frame
// pointer that doesn't move up the stack ends the walk (code built without frame pointers).
static long native_step(__u32 i, struct nwalk* w) {
  if (!w->fp || w->n >= FRAMES) return 1;
  __u32 z = 0;
  struct scratch* s = bpf_map_lookup_elem(&mb_scratch, &z);
  if (!s) return 1;
  __u64 ret = rd(w->fp + 8), next = rd(w->fp);
  if (!ret) return 1;
  __u32 n = w->n;
  if (n < FRAMES) s->frames[n] = ret;
  w->n = n + 1;
  if (next <= w->fp) return 1;
  w->fp = next;
  return 0;
}

static __noinline __u32 stack_of(__u32 pid, __u64 fp, __u64 sp, struct who* w0) {
  __u64 id = bpf_get_current_pid_tgid();
  w0->lang = L_NONE;
  w0->ctx = 0;
  w0->build = 0;
  struct php_proc* pp = bpf_map_lookup_elem(&php_pid, &pid);
  if (pp && pp->eg) {
    // PHP: ctx is the request's number, which joins a response (written by Apache after PHP has
    // finished, with no PHP frames) to the handler seen earlier in the same request.
    w0->lang = L_PHP;
    w0->build = pp->build;
    w0->ctx = pp->req & 0xffff;
    struct pwalk w = {.ed = rd(pp->eg), .pid = pid, .n = 0, .b = pp->build, .q = pp->req & 0xffff};
    bpf_loop(32, php_step, &w, 0);
    count(2);
    return w.n < FRAMES ? w.n : FRAMES;
  }
  __u64* ts = bpf_map_lookup_elem(&py_tstate, &id);
  if (ts && *ts) {
    __u64 t = *ts;
    w0->lang = L_PY;
    w0->ctx = rd(t + cfg.py_tstate_context);
    struct walk w = {.fr = rd(rd(t + cfg.py_tstate_cframe) + cfg.py_cframe_current), .pid = pid, .n = 0};
    bpf_loop(WALK, py_step, &w, 0);
    count(2);
    return w.n < FRAMES ? w.n : FRAMES;
  }
  __u32* b = bpf_map_lookup_elem(&js_pid_build, &pid);
  if (!b) {
    // Native: the return addresses (at a function's entry, the one on top of the stack first).
    w0->lang = L_NATIVE;
    struct nwalk nw = {.fp = fp, .n = 0};
    if (w0->entry) {
      __u32 z = 0;
      struct scratch* s = bpf_map_lookup_elem(&mb_scratch, &z);
      if (s) {
        s->frames[0] = rd(sp);
        nw.n = 1;
      }
    }
    bpf_loop(FRAMES, native_step, &nw, 0);
    return nw.n < FRAMES ? nw.n : FRAMES;
  }
  __u32 bi = *b;
  struct js_build* o = bpf_map_lookup_elem(&js_builds, &bi);
  if (!o) return 0;
  w0->lang = L_JS;
  w0->build = bi;
  // From the innermost JavaScript-to-C++ entry still live: its frame above the stack pointer now,
  // its return address and function as they were (else it has returned and the slot was reused).
  struct js_entries* en = bpf_map_lookup_elem(&js_entry, &id);
  if (en) {
    __u32 n = en->n;
    for (int k = 0; k < ENTRIES; k++) {
      if (n == 0 || n > ENTRIES) break;
      n--;
      __u32 at = n & (ENTRIES - 1);
      __u64 f = en->fp[at];
      if (f > sp && (rd(f + 8) ^ rd(f + o->fp_function)) == en->ret[at]) {
        fp = f;
        break;
      }
    }
  }
  struct jwalk w = {.fp = fp, .n = 0, .b = bi};
  bpf_loop(48, js_step, &w, 0);
  count(2);
  return w.n < FRAMES ? w.n : FRAMES;
}

static __always_inline void copy_frames(__u64* dst, __u32 n) {
  __u32 z = 0;
  struct scratch* s = bpf_map_lookup_elem(&mb_scratch, &z);
  if (s && n) __builtin_memcpy(dst, s->frames, sizeof(s->frames));
}

// ----------------------------------------------------------------------------------------- writes

// The socket behind a descriptor, or 0 when it isn't one.
static __always_inline struct sock* sock_of(__u64 fd) {
  struct task_struct* t = bpf_get_current_task_btf();
  struct file** fds = BPF_CORE_READ(t, files, fdt, fd);
  struct file* f = 0;
  if (bpf_probe_read_kernel(&f, sizeof(f), &fds[fd & 0xFFFFF]) != 0 || !f) return 0;
  umode_t mode = BPF_CORE_READ(f, f_inode, i_mode);
  if ((mode & 00170000) != 0140000) return 0;  // S_IFSOCK
  struct socket* s = BPF_CORE_READ(f, private_data);
  return s ? BPF_CORE_READ(s, sk) : 0;
}

// The ciphertext of the SSL_write just before on this thread: its descriptor and connection.
static __always_inline void tls_link(__u64 fd) {
  __u64 id = bpf_get_current_pid_tgid();
  __u64* ns = bpf_map_lookup_elem(&ssl_pend, &id);
  if (!ns) return;
  struct sock* sk = sock_of(fd);
  if (!sk || BPF_CORE_READ(sk, __sk_common.skc_family) != 2 || !BPF_CORE_READ(sk, __sk_common.skc_daddr)) return;
  struct mb_tls* e = bpf_ringbuf_reserve(&mb_events, sizeof(*e), 0);
  if (!e) {
    count(0);
    return;
  }
  e->kind = MB_TLS;
  e->pid = id >> 32;
  e->ns = *ns;
  e->fd = fd;
  e->la = BPF_CORE_READ(sk, __sk_common.skc_rcv_saddr);
  e->lp = BPF_CORE_READ(sk, __sk_common.skc_num);
  e->ra = BPF_CORE_READ(sk, __sk_common.skc_daddr);
  e->rp = __builtin_bswap16(BPF_CORE_READ(sk, __sk_common.skc_dport));
  e->failed = 0;
  bpf_ringbuf_submit(e, 0);
  bpf_map_delete_elem(&ssl_pend, &id);
}

// Which kind of message a buffer starts: 1 HTTP request, 2 Postgres, 3 HTTP response, 4 MySQL command
// (on port 3306 only, checked by the caller), 5 the Node preload's marker; 0 none.
static __always_inline int message_kind(const __u8* b) {
  if ((b[0] == 'G' && b[1] == 'E') || (b[0] == 'P' && (b[1] == 'O' || b[1] == 'U' || b[1] == 'A')) ||
      (b[0] == 'D' && b[1] == 'E') || (b[0] == 'H' && b[1] == 'E') || (b[0] == 'O' && b[1] == 'P' && b[3] != 'U'))
    return 1;
  if ((b[0] == 'Q' || b[0] == 'P') && b[1] == 0) return 2;
  if (b[0] == 'H' && b[1] == 'T') return 3;
  if (b[0] == 'O' && b[1] == 'P' && b[3] == 'U' && b[5] == '-') return 5;
  if (b[3] == 0 && (b[4] == 3 || b[4] == 22)) return 4;
  return 0;
}

static __always_inline void on_write(__u64 fd, __u64 buf, __u64 len, __u64 fp, __u64 sp) {
  if (!buf || len == 0) return;
  tls_link(fd);
  __u8 b[6] = {};
  bpf_probe_read_user(b, sizeof(b), (const void*)buf);
  // An HTTP request (GET, POST, PUT, PATCH, DELETE, HEAD, OPTIONS), a Postgres query ('Q') or parse
  // ('P'), a response (the handler's "HTTP/1.x"), or a MySQL command: a packet's 3-byte length and
  // sequence 0, then COM_QUERY (3) or COM_STMT_PREPARE (22), kept only to port 3306.
  int http = (b[0] == 'G' && b[1] == 'E') || (b[0] == 'P' && (b[1] == 'O' || b[1] == 'U' || b[1] == 'A')) ||
             (b[0] == 'D' && b[1] == 'E') || (b[0] == 'H' && b[1] == 'E') || (b[0] == 'O' && b[1] == 'P' && b[3] != 'U');
  int pg = (b[0] == 'Q' || b[0] == 'P') && b[1] == 0;
  int resp = b[0] == 'H' && b[1] == 'T';
  int my = b[3] == 0 && (b[4] == 3 || b[4] == 22);
  // The Node preload's marker (Core/observe/lang/js/optum_node_preload.js), written to /dev/null just
  // before a fetch request: "OPTUM-MADEBY1 <local port> <caller>"; kept as is, with no socket or stack.
  int marker = b[0] == 'O' && b[1] == 'P' && b[3] == 'U' && b[5] == '-';
  if (!(http || pg || resp || my || marker)) return;

  __u32 la = 0, ra = 0;
  __u16 lp = 0, rp = 0;
  if (!marker) {
    struct sock* sk = sock_of(fd);
    if (!sk) return;
    la = BPF_CORE_READ(sk, __sk_common.skc_rcv_saddr);
    lp = BPF_CORE_READ(sk, __sk_common.skc_num);
    ra = BPF_CORE_READ(sk, __sk_common.skc_daddr);
    rp = __builtin_bswap16(BPF_CORE_READ(sk, __sk_common.skc_dport));
    if (!(http || pg || resp) && rp != 3306) return;
  }
  __u64 id = bpf_get_current_pid_tgid();
  struct who wh = {.ctx = 0, .lang = L_JS, .build = 0};
  __u32 nframes = 0;
  if (!marker) nframes = stack_of(id >> 32, fp, sp, &wh);
  if (http && wh.lang == L_NATIVE) {
    __u64* r = bpf_map_lookup_elem(&go_req, &id);
    if (r) {
      wh.ctx = *r;
      bpf_map_delete_elem(&go_req, &id);
    }
  }
  struct mb_write* e = bpf_ringbuf_reserve(&mb_events, sizeof(*e), 0);
  if (!e) {
    count(0);
    return;
  }
  e->kind = MB_WRITE;
  e->pid = id >> 32;
  e->tid = (__u32)id;
  e->ns = bpf_ktime_get_ns();
  e->fd = fd;
  e->la = la, e->ra = ra, e->lp = lp, e->rp = rp;
  __u32 n = len < BYTES ? (__u32)len : BYTES;
  if (n > BYTES) n = BYTES;  // for the verifier
  e->nbytes = bpf_probe_read_user(e->bytes, n, (const void*)buf) == 0 ? n : 0;
  e->lang = wh.lang;
  e->ctx = wh.ctx;
  e->build = wh.build;
  e->tls = 0;
  e->nframes = nframes;
  copy_frames(e->frames, nframes);
  bpf_ringbuf_submit(e, 0);
  count(1);
}

struct iov {
  __u64 base, len;
};

// Where each socket connects (IPv4), and the stack that connected it: who made a request written
// later from an event loop, with no function of the program on the stack.
static __always_inline void on_connect(__u64 fd, __u64 sa, __u64 fp, __u64 sp) {
  __u16 family = 0;
  bpf_probe_read_user(&family, sizeof(family), (const void*)sa);
  if (family != 2) return;
  __u64 id = bpf_get_current_pid_tgid();
  __u64 handle = 0;
  __u64* h = bpf_map_lookup_elem(&js_connecting, &id);
  if (h) {
    handle = *h;
    bpf_map_delete_elem(&js_connecting, &id);
  }
  struct who wh = {};
  __u32 nframes = stack_of(id >> 32, fp, sp, &wh);
  struct mb_connect* e = bpf_ringbuf_reserve(&mb_events, sizeof(*e), 0);
  if (!e) {
    count(0);
    return;
  }
  e->kind = MB_CONNECT;
  e->pid = id >> 32;
  e->tid = (__u32)id;
  e->ns = bpf_ktime_get_ns();
  e->fd = fd;
  e->handle = handle;
  __u16 port = 0;
  bpf_probe_read_user(&port, sizeof(port), (const void*)(sa + 2));
  e->port = __builtin_bswap16(port);
  e->addr = 0;
  bpf_probe_read_user(&e->addr, sizeof(e->addr), (const void*)(sa + 4));
  e->pad = 0, e->pad2 = 0;
  e->lang = wh.lang;
  e->nframes = nframes;
  copy_frames(e->frames, nframes);
  bpf_ringbuf_submit(e, 0);
}

#define NR_write 1
#define NR_writev 20
#define NR_connect 42
#define NR_sendto 44
#define NR_sendmsg 46

SEC("tp_btf/sys_enter")
int BPF_PROG(mb_sys_enter, struct pt_regs* regs, long id) {
  if (id != NR_write && id != NR_writev && id != NR_sendto && id != NR_sendmsg && id != NR_connect) return 0;
  if (!in_scope()) return 0;
  __u64 a0 = BPF_CORE_READ(regs, di), a1 = BPF_CORE_READ(regs, si), a2 = BPF_CORE_READ(regs, dx);
  __u64 fp = BPF_CORE_READ(regs, bp), sp = BPF_CORE_READ(regs, sp);
  if (id == NR_connect) {
    on_connect(a0, a1, fp, sp);
    return 0;
  }
  // writev: the first buffer (the request or status line, or a statement); sendmsg: msg_iov[0]'s.
  if (id == NR_writev || id == NR_sendmsg) {
    struct iov v = {};
    bpf_probe_read_user(&v, sizeof(v), (const void*)(id == NR_writev ? a1 : rd(a1 + 16)));
    a1 = v.base, a2 = v.len;
  }
  on_write(a0, a1, a2, fp, sp);
  return 0;
}

// ------------------------------------------------------------------------------------------- Node

static __always_inline void js_seen(struct pt_regs* ctx) {  // the process's build: the probe's cookie
  __u32 pid = bpf_get_current_pid_tgid() >> 32;
  if (bpf_map_lookup_elem(&js_pid_build, &pid)) return;
  __u32 b = (__u32)bpf_get_attach_cookie(ctx);
  bpf_map_update_elem(&js_pid_build, &pid, &b, BPF_NOEXIST);
}

static __always_inline void record_stack(struct pt_regs* ctx, __u32 at, __u64 key) {
  __u64 id = bpf_get_current_pid_tgid();
  struct who wh = {.entry = 1};
  __u32 nframes = stack_of(id >> 32, PT_REGS_FP(ctx), PT_REGS_SP(ctx), &wh);
  struct mb_stack* e = bpf_ringbuf_reserve(&mb_events, sizeof(*e), 0);
  if (!e) {
    count(0);
    return;
  }
  e->kind = MB_STACK;
  e->lang = wh.lang;
  e->pid = id >> 32;
  e->tid = (__u32)id;
  e->ns = bpf_ktime_get_ns();
  e->key = key;
  e->at = at;
  e->nframes = nframes;
  copy_frames(e->frames, nframes);
  bpf_ringbuf_submit(e, 0);
}

// Where JavaScript calls into C++ (Node's bindings, V8's runtime): at the builtin's first instruction
// rbp is still its JavaScript caller's frame. Entries at or below a new one's stack pointer have
// returned. Each keeps the frame's return address and function (xor), which stay as they are while
// it runs.
SEC("uprobe")
int js_enter(struct pt_regs* ctx) {
  if (!in_scope()) return 0;
  js_seen(ctx);
  __u32 pid = bpf_get_current_pid_tgid() >> 32;
  __u32* b = bpf_map_lookup_elem(&js_pid_build, &pid);
  if (!b) return 0;
  __u32 bi = *b;
  struct js_build* o = bpf_map_lookup_elem(&js_builds, &bi);
  if (!o) return 0;
  __u64 id = bpf_get_current_pid_tgid();
  struct js_entries zero = {};
  struct js_entries* en = bpf_map_lookup_elem(&js_entry, &id);
  if (!en) {
    bpf_map_update_elem(&js_entry, &id, &zero, BPF_NOEXIST);
    en = bpf_map_lookup_elem(&js_entry, &id);
    if (!en) return 0;
  }
  __u64 sp = PT_REGS_SP(ctx), fp = PT_REGS_FP(ctx);
  __u32 n = en->n;
  for (int k = 0; k < ENTRIES; k++) {
    if (n == 0 || n > ENTRIES) break;
    if (en->sp[(n - 1) & (ENTRIES - 1)] > sp) break;
    n--;
  }
  if (n > ENTRIES - 1) n = ENTRIES - 1;
  en->sp[n & (ENTRIES - 1)] = sp;
  en->fp[n & (ENTRIES - 1)] = fp;
  en->ret[n & (ENTRIES - 1)] = rd(fp + 8) ^ rd(fp + o->fp_function);
  en->n = n + 1;
  return 0;
}

// node::HandleWrap::HandleWrap(env, object, handle, provider): every libuv-backed socket's wrapper,
// made synchronously inside http.request(); the stack then, keyed by the handle.
SEC("uprobe")
int js_handle_wrap(struct pt_regs* ctx) {
  if (!in_scope()) return 0;
  js_seen(ctx);
  record_stack(ctx, AT_HANDLE, PT_REGS_PARM4(ctx));
  return 0;
}

// uv_tcp_connect(req, handle, ...): the connect system call on this thread right after gets its
// descriptor; and the handle is an outgoing socket, whose later uv_refs are keep-alive reuses.
SEC("uprobe")
int js_tcp_connect(struct pt_regs* ctx) {
  if (!in_scope()) return 0;
  __u64 id = bpf_get_current_pid_tgid(), h = PT_REGS_PARM2(ctx);
  __u8 one = 1;
  bpf_map_update_elem(&js_connecting, &id, &h, BPF_ANY);
  bpf_map_update_elem(&js_connected, &h, &one, BPF_ANY);
  return 0;
}

// node::url::BindingData::Parse: fetch's synchronous start parses its URL while the caller is still
// on the stack; the stack then, keyed by the time.
SEC("uprobe")
int js_url_parse(struct pt_regs* ctx) {
  if (!in_scope()) return 0;
  js_seen(ctx);
  record_stack(ctx, AT_URL, bpf_ktime_get_ns());
  return 0;
}

// uv_ref(handle) on a connected handle: socket.ref() as Agent.addRequest hands an idle keep-alive
// socket to a new request, synchronously under the caller.
SEC("uprobe")
int js_uv_ref(struct pt_regs* ctx) {
  if (!in_scope()) return 0;
  __u64 h = PT_REGS_PARM1(ctx);
  if (!bpf_map_lookup_elem(&js_connected, &h)) return 0;
  js_seen(ctx);
  record_stack(ctx, AT_REF, h);
  return 0;
}

// -------------------------------------------------------------------------------------------- PHP

// php_request_startup: libphp's base (this function's address less its offset) gives the executor
// globals; each call is a new request.
SEC("uprobe")
int php_request(struct pt_regs* ctx) {
  if (!in_scope()) return 0;
  __u32 b = (__u32)bpf_get_attach_cookie(ctx);
  struct php_build* o = bpf_map_lookup_elem(&php_builds, &b);
  if (!o) return 0;
  __u32 pid = bpf_get_current_pid_tgid() >> 32;
  struct php_proc* pp = bpf_map_lookup_elem(&php_pid, &pid);
  struct php_proc fresh = {};
  if (!pp) {
    bpf_map_update_elem(&php_pid, &pid, &fresh, BPF_NOEXIST);
    pp = bpf_map_lookup_elem(&php_pid, &pid);
    if (!pp) return 0;
  }
  __u64 base = PT_REGS_IP(ctx) - o->request_startup;
  pp->eg = base + o->executor_globals + o->eg_current_execute_data;
  pp->build = b;
  pp->req = pp->req + 1;
  return 0;
}

// ------------------------------------------------------------------------------------------- TLS

// TLS plaintext about to be encrypted, at the library's write function's first instruction.
static __always_inline int tls_plain(struct pt_regs* ctx, __u64 buf, __u64 len, int track_return) {
  if (!in_scope()) return 0;
  if (!buf || !len) return 0;
  __u8 b[6] = {};
  bpf_probe_read_user(b, sizeof(b), (const void*)buf);
  int k = message_kind(b);
  if (k != 1 && k != 2 && k != 3) return 0;
  __u64 id = bpf_get_current_pid_tgid();
  struct who wh = {.entry = 1};
  __u32 nframes = stack_of(id >> 32, PT_REGS_FP(ctx), PT_REGS_SP(ctx), &wh);
  if (k == 1 && wh.lang == L_NATIVE) {
    __u64* r = bpf_map_lookup_elem(&go_req, &id);
    if (r) {
      wh.ctx = *r;
      bpf_map_delete_elem(&go_req, &id);
    }
  }
  struct mb_write* e = bpf_ringbuf_reserve(&mb_events, sizeof(*e), 0);
  if (!e) {
    count(0);
    return 0;
  }
  e->kind = MB_WRITE;
  e->pid = id >> 32;
  e->tid = (__u32)id;
  e->ns = bpf_ktime_get_ns();
  e->fd = 0;  // the ciphertext's write gives it (MB_TLS)
  e->la = e->ra = 0;
  e->lp = e->rp = 0;
  __u32 n = len < BYTES ? (__u32)len : BYTES;
  if (n > BYTES) n = BYTES;
  e->nbytes = bpf_probe_read_user(e->bytes, n, (const void*)buf) == 0 ? n : 0;
  e->lang = wh.lang;
  e->ctx = wh.ctx;
  e->build = wh.build;
  e->tls = 1;
  e->nframes = nframes;
  copy_frames(e->frames, nframes);
  __u64 ns = e->ns;
  bpf_ringbuf_submit(e, 0);
  bpf_map_update_elem(&ssl_pend, &id, &ns, BPF_ANY);
  if (track_return) bpf_map_update_elem(&ssl_cur, &id, &ns, BPF_ANY);
  count(1);
  return 0;
}

// SSL_write(ssl, buf, num) and SSL_write_ex(ssl, buf, num, &written): the plaintext.
SEC("uprobe")
int ssl_write(struct pt_regs* ctx) { return tls_plain(ctx, PT_REGS_PARM2(ctx), PT_REGS_PARM3(ctx), 1); }

// Go: crypto/tls.(*Conn).Write(c, b []byte), register ABI (Go 1.17+): c in rax, b's pointer in rbx and
// length in rcx. No return probe: Go moves goroutine stacks, which a uretprobe's rewritten return
// address doesn't survive.
SEC("uprobe")
int go_tls_write(struct pt_regs* ctx) { return tls_plain(ctx, ctx->bx, ctx->cx, 0); }

SEC("uretprobe")
int ssl_write_ret(struct pt_regs* ctx) {
  __u64 id = bpf_get_current_pid_tgid();
  __u64* ns = bpf_map_lookup_elem(&ssl_cur, &id);
  if (!ns) return 0;
  if ((int)PT_REGS_RC(ctx) <= 0) {
    struct mb_tls* e = bpf_ringbuf_reserve(&mb_events, sizeof(*e), 0);
    if (e) {
      e->kind = MB_TLS;
      e->pid = id >> 32;
      e->ns = *ns;
      e->fd = 0;
      e->la = e->ra = 0;
      e->lp = e->rp = 0;
      e->failed = 1;
      bpf_ringbuf_submit(e, 0);
    }
    bpf_map_delete_elem(&ssl_pend, &id);
  }
  bpf_map_delete_elem(&ssl_cur, &id);
  return 0;
}

// --------------------------------------------------------------------------------------- Go HTTP

// net/http.(*persistConn).roundTrip(pc, req *transportRequest): still on the caller's goroutine (it
// waits there for the response); the stack, keyed by the *Request the write loop writes: the
// transportRequest's first field. (Transport.RoundTrip's own request isn't always that one: it is
// copied when the body must be rewindable.)
SEC("uprobe")
int go_round_trip(struct pt_regs* ctx) {
  if (!in_scope()) return 0;
  record_stack(ctx, AT_GO_REQUEST, rd(ctx->bx));
  return 0;
}

// net/http.(*Request).write(r, ...): in the connection's write loop; r (rax) is the request whose
// bytes this thread writes next.
SEC("uprobe")
int go_request_write(struct pt_regs* ctx) {
  if (!in_scope()) return 0;
  __u64 id = bpf_get_current_pid_tgid(), r = ctx->ax;
  bpf_map_update_elem(&go_req, &id, &r, BPF_ANY);
  return 0;
}
