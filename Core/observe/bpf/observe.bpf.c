// SPDX-License-Identifier: GPL-2.0
// optum-observe's kernel side (docs/plans/kernel-observer.md): read-only probes, scoped in the
// kernel to the processes and containers the loader lists (default-deny), streamed through a ring
// buffer. Nothing outside the scope is ever copied out.
//
//   TLS        uprobes on OpenSSL's SSL_write/SSL_read and their _ex variants: plaintext, before
//              encryption and after decryption
//   syscalls   all through two programs on the generic syscall entry and exit (tp_btf sys_enter and
//              sys_exit), dispatched by number: the per-syscall tracepoints don't all reach BPF on
//              every kernel (on 7.0, sys_enter_write and sys_enter_openat mostly don't)
//   sockets    sendto/recvfrom, and write/writev/read on descriptors known to be sockets (connected or
//              accepted in scope): plaintext protocols (HTTP, Postgres), and the hello that opens a
//              TLS connection (its server name), whatever library or runtime encrypts it
//   connect    where each process connects (IPv4/IPv6 address and port)
//   adopted    a connection already open when the observer started (or opened unseen): a write or
//              read on a descriptor not yet known is checked against the kernel's socket, and a
//              connected TCP socket is taken on, with its peer, from then on
//   exec       every program started in scope: what runs, from where, by whom
//   files      files opened (read or written), renamed and deleted: their paths, never their contents
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>

char LICENSE[] SEC("license") = "GPL";

#define CHUNK 16384      // bytes per event; a larger buffer goes as several events
#define MAX_CHUNKS 16    // up to 256 KB copied of one call; the rest is counted, not copied
#define COMM_LEN 16

enum kind { K_TLS_WRITE = 1, K_TLS_READ = 2, K_SOCK_SEND = 3, K_SOCK_RECV = 4, K_CONNECT = 5, K_EXEC = 6,
            K_OPEN = 7, K_RENAME = 8, K_UNLINK = 9, K_ADOPT = 10 };
#define PATH_MAX_COPY 2048  // a path; a rename's second path starts here

struct event {
  __u32 kind, pid, tid, uid;
  __u64 ts, cgroup, stream;  // stream: the SSL object for TLS, the fd for sockets
  __u32 total, offset, len;  // the call's whole size, this chunk's offset and length
  __u16 family, port;        // connect
  __u8 addr[16];
  char comm[COMM_LEN];
  __u8 data[CHUNK];
};

struct {
  __uint(type, BPF_MAP_TYPE_RINGBUF);
  __uint(max_entries, 64 * 1024 * 1024);
} events SEC(".maps");

// The scope: process names and cgroups (containers). Empty both: nothing is observed.
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 256);
  __type(key, char[COMM_LEN]);
  __type(value, __u8);
} scope_comm SEC(".maps");
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 256);
  __type(key, __u64);
  __type(value, __u8);
} scope_cgroup SEC(".maps");

// Reads in flight: the buffer (and for _ex, the length pointer) at entry, read at return. TLS and
// socket reads are kept apart: an SSL_read can make a socket read of its own underneath (a datagram
// or custom BIO), which would otherwise overwrite the TLS read's entry and lose its plaintext.
struct pending {
  __u64 buf, len_ptr, stream;
};
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 16384);
  __type(key, __u64);
  __type(value, struct pending);
} tls_reads SEC(".maps");
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 16384);
  __type(key, __u64);
  __type(value, struct pending);
} sock_reads SEC(".maps");
// Descriptors known to be sockets, per process: set by connect and accept, cleared by close. write and
// read are copied only for these, never for files or pipes.
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 65536);
  __type(key, __u64);  // pid << 32 | fd
  __type(value, __u8);
} sock_fds SEC(".maps");
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 16384);
  __type(key, __u64);
  __type(value, __u8);
} accepting SEC(".maps");

static __always_inline __u64 fd_key(__u64 fd) { return (bpf_get_current_pid_tgid() & 0xFFFFFFFF00000000ULL) | (fd & 0xFFFFFFFF); }

// Opens in flight: the path and flags at entry, emitted at return with the descriptor (failed opens
// aren't work done).
struct pending_open {
  __u64 path, flags, dfd;
};
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 16384);
  __type(key, __u64);
  __type(value, struct pending_open);
} opens SEC(".maps");

// Counters the loader reports: events dropped when the ring buffer was full, bytes not copied.
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __uint(max_entries, 16);  // 0 dropped, 1 bytes not copied; 2.. how far each hook got, for --selftest; 8 adopted
  __type(key, __u32);
  __type(value, __u64);
} stats SEC(".maps");

static __always_inline int in_scope(void) {
  char comm[COMM_LEN] = {};
  bpf_get_current_comm(&comm, sizeof(comm));
  if (bpf_map_lookup_elem(&scope_comm, &comm)) return 1;
  __u64 cg = bpf_get_current_cgroup_id();
  if (bpf_map_lookup_elem(&scope_cgroup, &cg)) return 1;
  return 0;
}

static __always_inline void count(__u32 i, __u64 n) {
  __u64* v = bpf_map_lookup_elem(&stats, &i);
  if (v) __sync_fetch_and_add(v, n);
}

static __always_inline void emit(__u32 kind, __u64 stream, const void* buf, __u64 total) {
  if (!buf || total == 0) return;
  __u64 id = bpf_get_current_pid_tgid();
  for (int i = 0; i < MAX_CHUNKS; i++) {
    __u64 off = (__u64)i * CHUNK;
    if (off >= total) return;
    __u64 n = total - off;
    if (n > CHUNK) n = CHUNK;
    struct event* e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
    if (!e) {
      count(0, 1);
      return;
    }
    e->kind = kind;
    e->pid = id >> 32;
    e->tid = (__u32)id;
    e->uid = (__u32)bpf_get_current_uid_gid();
    e->ts = bpf_ktime_get_ns();
    e->cgroup = bpf_get_current_cgroup_id();
    e->stream = stream;
    e->total = total;
    e->offset = off;
    e->len = n;
    bpf_get_current_comm(&e->comm, sizeof(e->comm));
    n &= (CHUNK - 1) | CHUNK;  // bounded for the verifier
    if (n > CHUNK) n = CHUNK;
    if (bpf_probe_read_user(e->data, n, (const char*)buf + off) != 0) e->len = 0;
    bpf_ringbuf_submit(e, 0);
  }
  if (total > (__u64)MAX_CHUNKS * CHUNK) count(1, total - (__u64)MAX_CHUNKS * CHUNK);
}

// ------------------------------------------------------------------------------------------ TLS

SEC("uprobe")
int BPF_UPROBE(ssl_write, void* ssl, const void* buf, int num) {
  if (!in_scope() || num <= 0) return 0;
  emit(K_TLS_WRITE, (__u64)ssl, buf, (__u64)num);
  return 0;
}

SEC("uprobe")
int BPF_UPROBE(ssl_write_ex, void* ssl, const void* buf, __u64 num) {
  if (!in_scope()) return 0;
  emit(K_TLS_WRITE, (__u64)ssl, buf, num);
  return 0;
}

SEC("uprobe")
int BPF_UPROBE(ssl_read_enter, void* ssl, void* buf) {
  if (!in_scope()) return 0;
  __u64 id = bpf_get_current_pid_tgid();
  struct pending p = {.buf = (__u64)buf, .len_ptr = 0, .stream = (__u64)ssl};
  bpf_map_update_elem(&tls_reads, &id, &p, BPF_ANY);
  return 0;
}

SEC("uretprobe")
int BPF_URETPROBE(ssl_read_exit, int ret) {
  __u64 id = bpf_get_current_pid_tgid();
  struct pending* p = bpf_map_lookup_elem(&tls_reads, &id);
  if (!p) return 0;
  if (ret > 0) emit(K_TLS_READ, p->stream, (const void*)p->buf, (__u64)ret);
  bpf_map_delete_elem(&tls_reads, &id);
  return 0;
}

SEC("uprobe")
int BPF_UPROBE(ssl_read_ex_enter, void* ssl, void* buf, __u64 num, __u64* readbytes) {
  if (!in_scope()) return 0;
  __u64 id = bpf_get_current_pid_tgid();
  struct pending p = {.buf = (__u64)buf, .len_ptr = (__u64)readbytes, .stream = (__u64)ssl};
  bpf_map_update_elem(&tls_reads, &id, &p, BPF_ANY);
  return 0;
}

SEC("uretprobe")
int BPF_URETPROBE(ssl_read_ex_exit, int ret) {
  __u64 id = bpf_get_current_pid_tgid();
  struct pending* p = bpf_map_lookup_elem(&tls_reads, &id);
  if (!p) return 0;
  if (ret == 1 && p->len_ptr) {
    __u64 n = 0;
    bpf_probe_read_user(&n, sizeof(n), (const void*)p->len_ptr);
    emit(K_TLS_READ, p->stream, (const void*)p->buf, n);
  }
  bpf_map_delete_elem(&tls_reads, &id);
  return 0;
}

// -------------------------------------------------------------------------------------- sockets

static __always_inline int is_sock(__u64 fd);
static __always_inline int adopt(__u64 fd);

static __always_inline int tp_sendto(const __u64* args) {
  if (!in_scope()) return 0;
  if (!is_sock((__u64)args[0])) adopt((__u64)args[0]);  // an open connection's peer (a UDP socket isn't taken on)
  emit(K_SOCK_SEND, (__u64)args[0], (const void*)args[1], (__u64)args[2]);
  return 0;
}

static __always_inline int tp_recvfrom_enter(const __u64* args) {
  if (!in_scope()) return 0;
  if (!is_sock((__u64)args[0])) adopt((__u64)args[0]);
  __u64 id = bpf_get_current_pid_tgid();
  struct pending p = {.buf = (__u64)args[1], .len_ptr = 0, .stream = (__u64)args[0]};
  bpf_map_update_elem(&sock_reads, &id, &p, BPF_ANY);
  return 0;
}

static __always_inline int tp_recvfrom_exit(long ret) {
  __u64 id = bpf_get_current_pid_tgid();
  struct pending* p = bpf_map_lookup_elem(&sock_reads, &id);
  if (!p) return 0;
  if (ret > 0) emit(K_SOCK_RECV, p->stream, (const void*)p->buf, (__u64)ret);
  bpf_map_delete_elem(&sock_reads, &id);
  return 0;
}

static __always_inline int tp_connect(const __u64* args) {
  if (!in_scope()) return 0;
  {
    __u64 k = fd_key((__u64)args[0]);
    __u8 one = 1;
    if (bpf_map_update_elem(&sock_fds, &k, &one, BPF_ANY) == 0) count(7, 1);  // a socket noted
  }
  struct event* e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
  if (!e) {
    count(0, 1);
    return 0;
  }
  __u64 id = bpf_get_current_pid_tgid();
  e->kind = K_CONNECT;
  e->pid = id >> 32;
  e->tid = (__u32)id;
  e->uid = (__u32)bpf_get_current_uid_gid();
  e->ts = bpf_ktime_get_ns();
  e->cgroup = bpf_get_current_cgroup_id();
  e->stream = (__u64)args[0];
  e->total = e->offset = e->len = 0;
  bpf_get_current_comm(&e->comm, sizeof(e->comm));
  __u16 family = 0;
  const void* sa = (const void*)args[1];
  bpf_probe_read_user(&family, sizeof(family), sa);
  e->family = family;
  e->port = 0;
  __builtin_memset(e->addr, 0, sizeof(e->addr));
  if (family == 2) {  // AF_INET
    struct sockaddr_in in = {};
    bpf_probe_read_user(&in, sizeof(in), sa);
    e->port = __builtin_bswap16(in.sin_port);
    __builtin_memcpy(e->addr, &in.sin_addr, 4);
  } else if (family == 10) {  // AF_INET6
    struct sockaddr_in6 in6 = {};
    bpf_probe_read_user(&in6, sizeof(in6), sa);
    e->port = __builtin_bswap16(in6.sin6_port);
    __builtin_memcpy(e->addr, &in6.sin6_addr, 16);
  }
  bpf_ringbuf_submit(e, 0);
  return 0;
}

// ----------------------------------------------------------------------------------------- exec

SEC("tracepoint/sched/sched_process_exec")
int tp_exec(struct trace_event_raw_sched_process_exec* ctx) {
  if (!in_scope()) return 0;
  struct event* e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
  if (!e) {
    count(0, 1);
    return 0;
  }
  __u64 id = bpf_get_current_pid_tgid();
  e->kind = K_EXEC;
  e->pid = id >> 32;
  e->tid = (__u32)id;
  e->uid = (__u32)bpf_get_current_uid_gid();
  e->ts = bpf_ktime_get_ns();
  e->cgroup = bpf_get_current_cgroup_id();
  e->stream = 0;
  e->offset = 0;
  bpf_get_current_comm(&e->comm, sizeof(e->comm));
  unsigned off = ctx->__data_loc_filename & 0xFFFF;
  long n = bpf_probe_read_kernel_str(e->data, 4096, (const char*)ctx + off);
  e->len = n > 0 ? (__u32)n : 0;
  e->total = e->len;
  bpf_ringbuf_submit(e, 0);
  return 0;
}

// ---------------------------------------------------------------------------------------- files

static __always_inline struct event* file_event(__u32 kind) {
  struct event* e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
  if (!e) {
    count(0, 1);
    return 0;
  }
  __u64 id = bpf_get_current_pid_tgid();
  e->kind = kind;
  e->pid = id >> 32;
  e->tid = (__u32)id;
  e->uid = (__u32)bpf_get_current_uid_gid();
  e->ts = bpf_ktime_get_ns();
  e->cgroup = bpf_get_current_cgroup_id();
  e->stream = 0;
  e->total = e->offset = e->len = 0;
  e->family = e->port = 0;
  bpf_get_current_comm(&e->comm, sizeof(e->comm));
  return e;
}

static __always_inline int tp_openat_enter(const __u64* args) {
  if (!in_scope()) return 0;
  count(2, 1);  // an open in scope
  __u64 id = bpf_get_current_pid_tgid();
  struct pending_open p = {.path = (__u64)args[1], .flags = (__u64)args[2], .dfd = (__u64)args[0]};
  bpf_map_update_elem(&opens, &id, &p, BPF_ANY);
  return 0;
}

static __always_inline int tp_openat_exit(long ret) {
  __u64 id = bpf_get_current_pid_tgid();
  struct pending_open* p = bpf_map_lookup_elem(&opens, &id);
  if (!p) return 0;
  count(3, 1);  // its return
  if (ret >= 0) {
    struct event* e = file_event(K_OPEN);
    if (e) {
      count(4, 1);  // emitted
      e->stream = p->flags;  // O_WRONLY, O_CREAT...: read or written
      e->total = (__u32)ret;  // the descriptor
      e->offset = (__u32)p->dfd;   // AT_FDCWD: a relative path is from the working directory
      long n = bpf_probe_read_user_str(e->data, PATH_MAX_COPY, (const char*)p->path);
      e->len = n > 0 ? (__u32)n : 0;
      bpf_ringbuf_submit(e, 0);
    }
  }
  bpf_map_delete_elem(&opens, &id);
  return 0;
}

static __always_inline int renamed(const char* from, const char* to) {
  if (!in_scope()) return 0;
  struct event* e = file_event(K_RENAME);
  if (!e) return 0;
  long a = bpf_probe_read_user_str(e->data, PATH_MAX_COPY, from);
  long b = bpf_probe_read_user_str(e->data + PATH_MAX_COPY, PATH_MAX_COPY, to);
  e->len = a > 0 ? (__u32)a : 0;
  e->total = b > 0 ? (__u32)b : 0;
  bpf_ringbuf_submit(e, 0);
  return 0;
}

static __always_inline int deleted(const char* path) {
  if (!in_scope()) return 0;
  struct event* e = file_event(K_UNLINK);
  if (!e) return 0;
  long n = bpf_probe_read_user_str(e->data, PATH_MAX_COPY, path);
  e->len = n > 0 ? (__u32)n : 0;
  bpf_ringbuf_submit(e, 0);
  return 0;
}

// rename and unlink: the old calls (glibc's rename() and unlink() on x86-64) and the *at ones.
static __always_inline int tp_rename(const __u64* args) { return renamed((const char*)args[0], (const char*)args[1]); }
static __always_inline int tp_renameat(const __u64* args) { return renamed((const char*)args[1], (const char*)args[3]); }
static __always_inline int tp_renameat2(const __u64* args) { return renamed((const char*)args[1], (const char*)args[3]); }
static __always_inline int tp_unlink(const __u64* args) { return deleted((const char*)args[0]); }
static __always_inline int tp_unlinkat(const __u64* args) { return deleted((const char*)args[1]); }

// ------------------------------------------------------------------- sockets through write and read

static __always_inline int accept_enter(void) {
  if (!in_scope()) return 0;
  __u64 id = bpf_get_current_pid_tgid();
  __u8 one = 1;
  bpf_map_update_elem(&accepting, &id, &one, BPF_ANY);
  return 0;
}

static __always_inline int accept_exit(long ret) {
  __u64 id = bpf_get_current_pid_tgid();
  if (!bpf_map_lookup_elem(&accepting, &id)) return 0;
  bpf_map_delete_elem(&accepting, &id);
  if (ret < 0) return 0;
  __u64 k = fd_key((__u64)ret);
  __u8 one = 1;
  bpf_map_update_elem(&sock_fds, &k, &one, BPF_ANY);
  return 0;
}

static __always_inline int tp_accept4_enter(const __u64* args) { return accept_enter(); }
static __always_inline int tp_accept_enter(const __u64* args) { return accept_enter(); }
static __always_inline int tp_accept4_exit(long ret) { return accept_exit(ret); }
static __always_inline int tp_accept_exit(long ret) { return accept_exit(ret); }

static __always_inline int tp_close(const __u64* args) {
  __u64 k = fd_key((__u64)args[0]);
  bpf_map_delete_elem(&sock_fds, &k);
  return 0;
}

static __always_inline int is_sock(__u64 fd) {
  __u64 k = fd_key(fd);
  return bpf_map_lookup_elem(&sock_fds, &k) != 0;
}

// A descriptor not seen connected or accepted: a connected TCP socket (IPv4 or IPv6) is taken on, and
// its peer reported (K_ADOPT, laid out as a connect). Called only in scope.
static __always_inline int adopt(__u64 fd) {
  struct task_struct* t = bpf_get_current_task_btf();
  struct file** fds = BPF_CORE_READ(t, files, fdt, fd);
  struct file* f = 0;
  if (bpf_probe_read_kernel(&f, sizeof(f), &fds[fd & 0xFFFFF]) != 0 || !f) return 0;
  if ((BPF_CORE_READ(f, f_inode, i_mode) & 00170000) != 0140000) return 0;  // S_IFSOCK
  struct socket* so = BPF_CORE_READ(f, private_data);
  struct sock* sk = so ? BPF_CORE_READ(so, sk) : 0;
  if (!sk || BPF_CORE_READ(sk, sk_type) != 1) return 0;  // SOCK_STREAM
  __u16 family = BPF_CORE_READ(sk, __sk_common.skc_family);
  if ((family != 2 && family != 10) || !BPF_CORE_READ(sk, __sk_common.skc_dport)) return 0;  // connected IPv4/IPv6
  __u64 k = fd_key(fd);
  __u8 one = 1;
  bpf_map_update_elem(&sock_fds, &k, &one, BPF_ANY);
  count(8, 1);  // a connection adopted
  struct event* e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
  if (!e) {
    count(0, 1);
    return 1;
  }
  __u64 id = bpf_get_current_pid_tgid();
  e->kind = K_ADOPT;
  e->pid = id >> 32;
  e->tid = (__u32)id;
  e->uid = (__u32)bpf_get_current_uid_gid();
  e->ts = bpf_ktime_get_ns();
  e->cgroup = bpf_get_current_cgroup_id();
  e->stream = fd;
  e->total = e->offset = e->len = 0;
  bpf_get_current_comm(&e->comm, sizeof(e->comm));
  e->family = family;
  e->port = __builtin_bswap16(BPF_CORE_READ(sk, __sk_common.skc_dport));
  __builtin_memset(e->addr, 0, sizeof(e->addr));
  if (family == 2) {
    __u32 a = BPF_CORE_READ(sk, __sk_common.skc_daddr);
    __builtin_memcpy(e->addr, &a, 4);
  } else {
    BPF_CORE_READ_INTO(&e->addr, sk, __sk_common.skc_v6_daddr.in6_u.u6_addr8);
  }
  bpf_ringbuf_submit(e, 0);
  return 1;
}

// A socket this observer copies: known, or adopted now. In scope only (checked first: adopting reads
// the task's file table).
static __always_inline int sock_in_scope(__u64 fd) {
  if (!in_scope()) return 0;
  return is_sock(fd) || adopt(fd);
}

static __always_inline int tp_write(const __u64* args) {
  if (!in_scope()) return 0;
  count(5, 1);  // a write in scope
  if (!is_sock((__u64)args[0]) && !adopt((__u64)args[0])) return 0;
  count(6, 1);  // ...on a known socket
  emit(K_SOCK_SEND, (__u64)args[0], (const void*)args[1], (__u64)args[2]);
  return 0;
}

struct iov {
  __u64 base, len;
};

static __always_inline int tp_writev(const __u64* args) {
  if (!sock_in_scope((__u64)args[0])) return 0;
  const struct iov* v = (const struct iov*)args[1];
  __u64 n = (__u64)args[2];
  for (int i = 0; i < 4; i++) {  // the first buffers of a gathered write (headers, then body)
    if ((__u64)i >= n) break;
    struct iov one = {};
    if (bpf_probe_read_user(&one, sizeof(one), &v[i]) != 0) break;
    emit(K_SOCK_SEND, (__u64)args[0], (const void*)one.base, one.len);
  }
  return 0;
}

static __always_inline int tp_read_enter(const __u64* args) {
  if (!sock_in_scope((__u64)args[0])) return 0;
  __u64 id = bpf_get_current_pid_tgid();
  struct pending p = {.buf = (__u64)args[1], .len_ptr = 0, .stream = (__u64)args[0]};
  bpf_map_update_elem(&sock_reads, &id, &p, BPF_ANY);
  return 0;
}

static __always_inline int tp_read_exit(long ret) {
  __u64 id = bpf_get_current_pid_tgid();
  struct pending* p = bpf_map_lookup_elem(&sock_reads, &id);
  if (!p) return 0;
  if (ret > 0) emit(K_SOCK_RECV, p->stream, (const void*)p->buf, (__u64)ret);
  bpf_map_delete_elem(&sock_reads, &id);
  return 0;
}

// ------------------------------------------------------------------------------ syscall dispatch
//
// x86-64 syscall numbers. Most syscalls stop at the switch: one comparison, then in_scope only for
// the ones handled.
#define NR_read 0
#define NR_write 1
#define NR_close 3
#define NR_writev 20
#define NR_connect 42
#define NR_accept 43
#define NR_sendto 44
#define NR_recvfrom 45
#define NR_rename 82
#define NR_unlink 87
#define NR_openat 257
#define NR_unlinkat 263
#define NR_renameat 264
#define NR_accept4 288
#define NR_renameat2 316

SEC("tp_btf/sys_enter")
int BPF_PROG(sys_enter_all, struct pt_regs* regs, long id) {
  switch (id) {
    case NR_read: case NR_write: case NR_close: case NR_writev: case NR_connect: case NR_accept: case NR_sendto: case NR_recvfrom:
    case NR_rename: case NR_unlink: case NR_openat: case NR_unlinkat: case NR_renameat: case NR_accept4: case NR_renameat2:
      break;
    default:
      return 0;
  }
  __u64 args[6];
  args[0] = BPF_CORE_READ(regs, di);
  args[1] = BPF_CORE_READ(regs, si);
  args[2] = BPF_CORE_READ(regs, dx);
  args[3] = BPF_CORE_READ(regs, r10);
  args[4] = BPF_CORE_READ(regs, r8);
  args[5] = BPF_CORE_READ(regs, r9);
  switch (id) {
    case NR_read: return tp_read_enter(args);
    case NR_write: return tp_write(args);
    case NR_close: return tp_close(args);
    case NR_writev: return tp_writev(args);
    case NR_connect: return tp_connect(args);
    case NR_accept: return tp_accept_enter(args);
    case NR_accept4: return tp_accept4_enter(args);
    case NR_sendto: return tp_sendto(args);
    case NR_recvfrom: return tp_recvfrom_enter(args);
    case NR_rename: return tp_rename(args);
    case NR_renameat: return tp_renameat(args);
    case NR_renameat2: return tp_renameat2(args);
    case NR_unlink: return tp_unlink(args);
    case NR_unlinkat: return tp_unlinkat(args);
    case NR_openat: return tp_openat_enter(args);
  }
  return 0;
}

SEC("tp_btf/sys_exit")
int BPF_PROG(sys_exit_all, struct pt_regs* regs, long ret) {
  const long id = BPF_CORE_READ(regs, orig_ax);
  switch (id) {
    case NR_read: return tp_read_exit(ret);
    case NR_recvfrom: return tp_recvfrom_exit(ret);
    case NR_openat: return tp_openat_exit(ret);
    case NR_accept: return tp_accept_exit(ret);
    case NR_accept4: return tp_accept4_exit(ret);
  }
  return 0;
}
