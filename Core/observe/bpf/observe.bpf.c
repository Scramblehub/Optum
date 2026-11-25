// SPDX-License-Identifier: GPL-2.0
// optum-observe's kernel side (docs/plans/kernel-observer.md): read-only probes, scoped in the
// kernel to the processes and containers the loader lists (default-deny), streamed through a ring
// buffer. Nothing outside the scope is ever copied out.
//
//   TLS        uprobes on OpenSSL's SSL_write/SSL_read and their _ex variants: plaintext, before
//              encryption and after decryption
//   sockets    sendto/recvfrom, and write/writev/read on descriptors known to be sockets (connected or
//              accepted in scope): plaintext protocols (HTTP, Postgres), and the hello that opens a
//              TLS connection (its server name), whatever library or runtime encrypts it
//   connect    where each process connects (IPv4/IPv6 address and port)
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
            K_OPEN = 7, K_RENAME = 8, K_UNLINK = 9 };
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
  __uint(max_entries, 2);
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

SEC("tracepoint/syscalls/sys_enter_sendto")
int tp_sendto(struct trace_event_raw_sys_enter* ctx) {
  if (!in_scope()) return 0;
  emit(K_SOCK_SEND, (__u64)ctx->args[0], (const void*)ctx->args[1], (__u64)ctx->args[2]);
  return 0;
}

SEC("tracepoint/syscalls/sys_enter_recvfrom")
int tp_recvfrom_enter(struct trace_event_raw_sys_enter* ctx) {
  if (!in_scope()) return 0;
  __u64 id = bpf_get_current_pid_tgid();
  struct pending p = {.buf = (__u64)ctx->args[1], .len_ptr = 0, .stream = (__u64)ctx->args[0]};
  bpf_map_update_elem(&sock_reads, &id, &p, BPF_ANY);
  return 0;
}

SEC("tracepoint/syscalls/sys_exit_recvfrom")
int tp_recvfrom_exit(struct trace_event_raw_sys_exit* ctx) {
  __u64 id = bpf_get_current_pid_tgid();
  struct pending* p = bpf_map_lookup_elem(&sock_reads, &id);
  if (!p) return 0;
  if (ctx->ret > 0) emit(K_SOCK_RECV, p->stream, (const void*)p->buf, (__u64)ctx->ret);
  bpf_map_delete_elem(&sock_reads, &id);
  return 0;
}

SEC("tracepoint/syscalls/sys_enter_connect")
int tp_connect(struct trace_event_raw_sys_enter* ctx) {
  if (!in_scope()) return 0;
  {
    __u64 k = fd_key((__u64)ctx->args[0]);
    __u8 one = 1;
    bpf_map_update_elem(&sock_fds, &k, &one, BPF_ANY);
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
  e->stream = (__u64)ctx->args[0];
  e->total = e->offset = e->len = 0;
  bpf_get_current_comm(&e->comm, sizeof(e->comm));
  __u16 family = 0;
  const void* sa = (const void*)ctx->args[1];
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

SEC("tracepoint/syscalls/sys_enter_openat")
int tp_openat_enter(struct trace_event_raw_sys_enter* ctx) {
  if (!in_scope()) return 0;
  __u64 id = bpf_get_current_pid_tgid();
  struct pending_open p = {.path = (__u64)ctx->args[1], .flags = (__u64)ctx->args[2], .dfd = (__u64)ctx->args[0]};
  bpf_map_update_elem(&opens, &id, &p, BPF_ANY);
  return 0;
}

SEC("tracepoint/syscalls/sys_exit_openat")
int tp_openat_exit(struct trace_event_raw_sys_exit* ctx) {
  __u64 id = bpf_get_current_pid_tgid();
  struct pending_open* p = bpf_map_lookup_elem(&opens, &id);
  if (!p) return 0;
  if (ctx->ret >= 0) {
    struct event* e = file_event(K_OPEN);
    if (e) {
      e->stream = p->flags;  // O_WRONLY, O_CREAT...: read or written
      e->total = (__u32)ctx->ret;  // the descriptor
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
SEC("tracepoint/syscalls/sys_enter_rename")
int tp_rename(struct trace_event_raw_sys_enter* ctx) { return renamed((const char*)ctx->args[0], (const char*)ctx->args[1]); }
SEC("tracepoint/syscalls/sys_enter_renameat")
int tp_renameat(struct trace_event_raw_sys_enter* ctx) { return renamed((const char*)ctx->args[1], (const char*)ctx->args[3]); }
SEC("tracepoint/syscalls/sys_enter_renameat2")
int tp_renameat2(struct trace_event_raw_sys_enter* ctx) { return renamed((const char*)ctx->args[1], (const char*)ctx->args[3]); }
SEC("tracepoint/syscalls/sys_enter_unlink")
int tp_unlink(struct trace_event_raw_sys_enter* ctx) { return deleted((const char*)ctx->args[0]); }
SEC("tracepoint/syscalls/sys_enter_unlinkat")
int tp_unlinkat(struct trace_event_raw_sys_enter* ctx) { return deleted((const char*)ctx->args[1]); }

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

SEC("tracepoint/syscalls/sys_enter_accept4")
int tp_accept4_enter(struct trace_event_raw_sys_enter* ctx) { return accept_enter(); }
SEC("tracepoint/syscalls/sys_enter_accept")
int tp_accept_enter(struct trace_event_raw_sys_enter* ctx) { return accept_enter(); }
SEC("tracepoint/syscalls/sys_exit_accept4")
int tp_accept4_exit(struct trace_event_raw_sys_exit* ctx) { return accept_exit(ctx->ret); }
SEC("tracepoint/syscalls/sys_exit_accept")
int tp_accept_exit(struct trace_event_raw_sys_exit* ctx) { return accept_exit(ctx->ret); }

SEC("tracepoint/syscalls/sys_enter_close")
int tp_close(struct trace_event_raw_sys_enter* ctx) {
  __u64 k = fd_key((__u64)ctx->args[0]);
  bpf_map_delete_elem(&sock_fds, &k);
  return 0;
}

static __always_inline int is_sock(__u64 fd) {
  __u64 k = fd_key(fd);
  return bpf_map_lookup_elem(&sock_fds, &k) != 0;
}

SEC("tracepoint/syscalls/sys_enter_write")
int tp_write(struct trace_event_raw_sys_enter* ctx) {
  if (!is_sock((__u64)ctx->args[0]) || !in_scope()) return 0;
  emit(K_SOCK_SEND, (__u64)ctx->args[0], (const void*)ctx->args[1], (__u64)ctx->args[2]);
  return 0;
}

struct iov {
  __u64 base, len;
};

SEC("tracepoint/syscalls/sys_enter_writev")
int tp_writev(struct trace_event_raw_sys_enter* ctx) {
  if (!is_sock((__u64)ctx->args[0]) || !in_scope()) return 0;
  const struct iov* v = (const struct iov*)ctx->args[1];
  __u64 n = (__u64)ctx->args[2];
  for (int i = 0; i < 4; i++) {  // the first buffers of a gathered write (headers, then body)
    if ((__u64)i >= n) break;
    struct iov one = {};
    if (bpf_probe_read_user(&one, sizeof(one), &v[i]) != 0) break;
    emit(K_SOCK_SEND, (__u64)ctx->args[0], (const void*)one.base, one.len);
  }
  return 0;
}

SEC("tracepoint/syscalls/sys_enter_read")
int tp_read_enter(struct trace_event_raw_sys_enter* ctx) {
  if (!is_sock((__u64)ctx->args[0]) || !in_scope()) return 0;
  __u64 id = bpf_get_current_pid_tgid();
  struct pending p = {.buf = (__u64)ctx->args[1], .len_ptr = 0, .stream = (__u64)ctx->args[0]};
  bpf_map_update_elem(&sock_reads, &id, &p, BPF_ANY);
  return 0;
}

SEC("tracepoint/syscalls/sys_exit_read")
int tp_read_exit(struct trace_event_raw_sys_exit* ctx) {
  __u64 id = bpf_get_current_pid_tgid();
  struct pending* p = bpf_map_lookup_elem(&sock_reads, &id);
  if (!p) return 0;
  if (ctx->ret > 0) emit(K_SOCK_RECV, p->stream, (const void*)p->buf, (__u64)ctx->ret);
  bpf_map_delete_elem(&sock_reads, &id);
  return 0;
}
