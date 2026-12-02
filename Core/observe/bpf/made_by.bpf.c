// SPDX-License-Identifier: GPL-2.0
// optum-observe's made-by layer (docs/observer-architecture.md, layer 2): at each socket write that
// starts an HTTP request, an HTTP response, a Postgres message or a MySQL command, the stack of the
// program's own language at that moment, and the connection's two ends. Loaded only with --made-by.
// The port of Core/observe/made_by/made_by.bt (bpftrace) into the C++ observer; the languages so far:
//
//   Python  the thread state, recorded at each frame evaluation (_PyEval_EvalFrameDefault; run with
//           PYTHONPERFSUPPORT=1 so it is called per frame), gives the current frame and those below it;
//           each code object is named once (its qualified name and file)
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

enum mb_kind { MB_WRITE = 1, MB_CONNECT = 2, MB_NAME = 3 };
enum mb_lang { L_NONE = 0, L_PY = 1, L_JS = 2, L_PHP = 3 };

struct mb_write {
  __u32 kind, lang, pid, tid;
  __u64 ns, fd, ctx;           // ctx: Python's running contextvars Context (asyncio's task)
  __u32 la, ra;                // local and remote IPv4 address, as the kernel keeps them
  __u16 lp, rp;                // local and remote port
  __u32 nframes, nbytes;
  __u64 frames[FRAMES];
  __u8 bytes[BYTES];
};

struct mb_connect {
  __u32 kind, lang, pid, tid;
  __u64 ns, fd;
  __u32 addr;
  __u16 port, pad;
  __u32 nframes, pad2;
  __u64 frames[FRAMES];
};

struct mb_name {
  __u32 kind, lang, pid, pad;
  __u64 addr;
  char name[NAME_LEN];
  char file[FILE_LEN];
};

// The runtimes' offsets, from the loader (made_by.cpp).
#include "made_by_config.h"
const volatile struct config cfg = {};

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

// Functions already named, per process (pid << 48 ^ address: a code object, a SharedFunctionInfo).
struct {
  __uint(type, BPF_MAP_TYPE_LRU_HASH);
  __uint(max_entries, 262144);
  __type(key, __u64);
  __type(value, __u8);
} named SEC(".maps");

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

SEC("uprobe")
int BPF_UPROBE(py_eval, void* tstate) {
  if (!in_scope()) return 0;
  __u64 id = bpf_get_current_pid_tgid();
  __u64 ts = (__u64)tstate;
  bpf_map_update_elem(&py_tstate, &id, &ts, BPF_ANY);
  return 0;
}

static __always_inline void py_name(__u32 pid, __u64 code) {
  __u64 k = ((__u64)pid << 48) ^ code;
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
  n->name[0] = n->file[0] = 0;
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

// The current thread's stack in its own language, into the scratch space, innermost first; *lang
// says which. Returns how many frames.
static __noinline __u32 stack_of(__u32 pid, __u32* lang, __u64* ctx) {
  __u64 id = bpf_get_current_pid_tgid();
  __u64* ts = bpf_map_lookup_elem(&py_tstate, &id);
  *lang = L_NONE;
  *ctx = 0;
  if (!ts || !*ts) return 0;
  __u64 t = *ts;
  *lang = L_PY;
  *ctx = rd(t + cfg.py_tstate_context);
  struct walk w = {.fr = rd(rd(t + cfg.py_tstate_cframe) + cfg.py_cframe_current), .pid = pid, .n = 0};
  bpf_loop(WALK, py_step, &w, 0);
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

static __always_inline void on_write(__u64 fd, __u64 buf, __u64 len) {
  if (!buf || len == 0) return;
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
  __u32 lang = L_JS, nframes = 0;
  __u64 ctx = 0;
  if (!marker) nframes = stack_of(id >> 32, &lang, &ctx);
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
  e->lang = lang;
  e->ctx = ctx;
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
static __always_inline void on_connect(__u64 fd, __u64 sa) {
  __u16 family = 0;
  bpf_probe_read_user(&family, sizeof(family), (const void*)sa);
  if (family != 2) return;
  __u64 id = bpf_get_current_pid_tgid();
  __u32 lang = L_NONE;
  __u64 ctx = 0;
  __u32 nframes = stack_of(id >> 32, &lang, &ctx);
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
  __u16 port = 0;
  bpf_probe_read_user(&port, sizeof(port), (const void*)(sa + 2));
  e->port = __builtin_bswap16(port);
  e->addr = 0;
  bpf_probe_read_user(&e->addr, sizeof(e->addr), (const void*)(sa + 4));
  e->pad = 0, e->pad2 = 0;
  e->lang = lang;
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
  if (id == NR_connect) {
    on_connect(a0, a1);
    return 0;
  }
  // writev: the first buffer (the request or status line, or a statement); sendmsg: msg_iov[0]'s.
  if (id == NR_writev || id == NR_sendmsg) {
    struct iov v = {};
    bpf_probe_read_user(&v, sizeof(v), (const void*)(id == NR_writev ? a1 : rd(a1 + 16)));
    a1 = v.base, a2 = v.len;
  }
  on_write(a0, a1, a2);
  return 0;
}
