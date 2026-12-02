// optum-observe: the user-space side of the kernel observer (docs/plans/kernel-observer.md).
//
//   sudo optum-observe --comm NAME... --cgroup NAME=/sys/fs/cgroup/... [--libssl PATH]... [--seconds N]
//        | python3 testco/observe/ebpf/to_recordings.py ...
//
// Loads the eBPF programs (observe.bpf.c), scoped in the kernel to the named processes and cgroups,
// and turns what they see into JSON lines on standard output: never onto disk, because it is
// plaintext (keys, personal data). The converter redacts and pseudonymises it with the recorder's
// own rules before anything is written.
//
//   {"kind": "http", "via": "tls"|"socket", "process", "started", "duration_ms", "method", "path",
//    "query", "request": {"headers", "body"}, "response": {"status", "headers", "body"}}
//   {"kind": "sql", "process", "started", "query", "tag"}          the Postgres wire protocol
//   {"kind": "connect", "process", "at", "address", "port"}
//   {"kind": "exec", "process", "at", "file"}
//   {"kind": "stats", ...}                                          on exit: drops, bytes not copied
//
// A separate program from `optum`, so only it needs the capabilities (CAP_BPF, CAP_PERFMON).

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <grp.h>
#include <pwd.h>
#include <bpf/libbpf.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "observe.skel.h"
#include "identity.hpp"
#include "tls_hello.hpp"
#include "made_by.hpp"
#include "calls.hpp"

namespace {

using json = nlohmann::ordered_json;

constexpr int kChunk = 16384;
enum Kind { K_TLS_WRITE = 1, K_TLS_READ = 2, K_SOCK_SEND = 3, K_SOCK_RECV = 4, K_CONNECT = 5, K_EXEC = 6, K_OPEN = 7, K_RENAME = 8, K_UNLINK = 9,
            K_ADOPT = 10 };
constexpr size_t kPathCopy = 2048;  // as the kernel side's PATH_MAX_COPY

struct Event {  // as observe.bpf.c lays it out
  uint32_t kind, pid, tid, uid;
  uint64_t ts, cgroup, stream;
  uint32_t total, offset, len;
  uint16_t family, port;
  uint8_t addr[16];
  char comm[16];
  uint8_t data[kChunk];
};

volatile sig_atomic_t stop = 0;
double wall_offset = 0;  // realtime - monotonic, so kernel times become wall times
std::map<uint64_t, std::string> cgroup_names;
std::map<uint32_t, json> procs;  // pid -> {pid, name, exe, container}
long long exchanges = 0, sql_messages = 0, desyncs = 0, events_seen = 0, adopted = 0;
std::string last_sql;  // for the self-test
std::vector<std::string> last_file_ops;  // for the self-test
std::map<std::string, long long> by_kind;
const char* kind_name(uint32_t k) {
  switch (k) {
    case K_TLS_WRITE: return "tls_write";
    case K_TLS_READ: return "tls_read";
    case K_SOCK_SEND: return "socket_send";
    case K_SOCK_RECV: return "socket_recv";
    case K_CONNECT: return "connect";
    case K_EXEC: return "exec";
    case K_OPEN: return "file_open";
    case K_RENAME: return "file_rename";
    case K_UNLINK: return "file_delete";
    case K_ADOPT: return "adopted_connection";
  }
  return "other";
}
bool selftest_mode = false;

std::string iso(uint64_t ns) {
  const double t = static_cast<double>(ns) / 1e9 + wall_offset;
  const time_t s = static_cast<time_t>(t);
  struct tm tm {};
  gmtime_r(&s, &tm);
  char buf[40];
  strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", &tm);
  char out[48];
  snprintf(out, sizeof out, "%s.%03dZ", buf, static_cast<int>((t - static_cast<double>(s)) * 1000));
  return out;
}

// The script an interpreter runs ("python3 /app/crm_sync.py --since x" -> "/app/crm_sync.py"): its
// first argument that names a file of code. Only that path is kept, never the rest of the command line
// (it can hold passwords). Several components often share one interpreter and one container; the
// script is what tells them apart.
std::string program_of(uint32_t pid) {
  std::ifstream f("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
  if (!f) return "";
  std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  std::vector<std::string> args;
  for (size_t i = 0; i < all.size();) {
    const size_t z = all.find('\0', i);
    args.push_back(all.substr(i, z == std::string::npos ? std::string::npos : z - i));
    if (z == std::string::npos) break;
    i = z + 1;
  }
  static const char* kCode[] = {".py", ".js", ".mjs", ".cjs", ".ts", ".rb", ".php", ".pl", ".sh", ".jar"};
  for (size_t i = 1; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (a.empty() || a[0] == '-') {
      if (a == "-m" && i + 1 < args.size()) return "-m " + args[i + 1];  // python -m package.module
      continue;
    }
    for (const char* ext : kCode)
      if (a.size() > std::strlen(ext) && a.compare(a.size() - std::strlen(ext), std::strlen(ext), ext) == 0) return a;
    return "";  // the first argument isn't a file of code: nothing to tell
  }
  return "";
}

std::function<void(pid_t)> probe_tls_of;  // set in main: attach the TLS probes to a process's OpenSSL

json process_of(const Event& e) {
  auto it = procs.find(e.pid);
  if (it != procs.end()) return it->second;
  if (probe_tls_of) probe_tls_of(static_cast<pid_t>(e.pid));  // first seen: its own OpenSSL (a container's, Node's)
  json p = {{"pid", e.pid}, {"name", std::string(e.comm, strnlen(e.comm, sizeof e.comm))}};
  char exe[512];
  const std::string link = "/proc/" + std::to_string(e.pid) + "/exe";
  const ssize_t n = readlink(link.c_str(), exe, sizeof exe - 1);
  if (n > 0) p["exe"] = std::string(exe, static_cast<size_t>(n));
  const std::string prog = program_of(e.pid);
  if (!prog.empty()) p["program"] = prog;
  p["identity"] = optum_observe::identity_of(static_cast<pid_t>(e.pid), prog);
  if (auto c = cgroup_names.find(e.cgroup); c != cgroup_names.end()) p["container"] = c->second;
  p["uid"] = e.uid;
  procs[e.pid] = p;
  return p;
}

// ---------------------------------------------------------------------------- body helpers

std::string b64(const std::string& s) {
  static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  int val = 0, bits = -6;
  for (unsigned char c : s) {
    val = (val << 8) + c;
    bits += 8;
    while (bits >= 0) {
      out.push_back(t[(val >> bits) & 0x3F]);
      bits -= 6;
    }
  }
  if (bits > -6) out.push_back(t[((val << 8) >> (bits + 8)) & 0x3F]);
  while (out.size() % 4) out.push_back('=');
  return out;
}

bool utf8(const std::string& s) {
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    const int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (!n || i + n > s.size()) return false;
    for (int k = 1; k < n; ++k)
      if ((static_cast<unsigned char>(s[i + k]) >> 6) != 2) return false;
    if (n == 1 && c < 0x20 && c != '\n' && c != '\r' && c != '\t') return false;
    i += n;
  }
  return true;
}

std::optional<std::string> inflate_body(const std::string& in, bool gzip) {
  z_stream z{};
  if (inflateInit2(&z, gzip ? 16 + MAX_WBITS : MAX_WBITS) != Z_OK) return std::nullopt;
  z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
  z.avail_in = static_cast<uInt>(in.size());
  std::string out;
  char buf[65536];
  int rc;
  do {
    z.next_out = reinterpret_cast<Bytef*>(buf);
    z.avail_out = sizeof buf;
    rc = inflate(&z, Z_NO_FLUSH);
    if (rc != Z_OK && rc != Z_STREAM_END) {
      inflateEnd(&z);
      return std::nullopt;
    }
    out.append(buf, sizeof buf - z.avail_out);
  } while (rc != Z_STREAM_END && z.avail_in > 0);
  inflateEnd(&z);
  return out;
}

json body_json(const std::string& raw, const std::map<std::string, std::string>& h) {
  std::string body = raw;
  json out = json::object();
  if (auto it = h.find("content-encoding"); it != h.end()) {
    if (it->second == "gzip" || it->second == "deflate") {
      if (auto d = inflate_body(raw, it->second == "gzip")) body = *d;
      else return {{"encoding", it->second}, {"note", "could not be inflated"}};
    } else if (it->second != "identity") {
      return {{"encoding", it->second}, {"note", "not decoded (only gzip and deflate are)"}, {"bytes", raw.size()}};
    }
  }
  if (body.empty()) return nullptr;
  if (utf8(body)) return body;
  return {{"base64", b64(body)}};
}

// ---------------------------------------------------------------------------- HTTP/1.1

struct Message {
  std::string start;  // request line or status line
  std::map<std::string, std::string> headers;
  std::string body;
  uint64_t ts = 0;
};

// One complete HTTP/1 message off the front of `buf`, or nothing yet.
std::optional<Message> take_http(std::string& buf, bool request, uint64_t ts) {
  const auto end = buf.find("\r\n\r\n");
  if (end == std::string::npos) return std::nullopt;
  Message m;
  m.ts = ts;
  size_t line_end = buf.find("\r\n");
  m.start = buf.substr(0, line_end);
  size_t pos = line_end + 2;
  while (pos < end) {
    const size_t e = buf.find("\r\n", pos);
    const std::string line = buf.substr(pos, e - pos);
    const size_t colon = line.find(':');
    if (colon != std::string::npos) {
      std::string k = line.substr(0, colon), v = line.substr(colon + 1);
      for (auto& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      while (!v.empty() && v.front() == ' ') v.erase(0, 1);
      m.headers[k] = v;
    }
    pos = e + 2;
  }
  size_t body_start = end + 4;
  if (auto te = m.headers.find("transfer-encoding"); te != m.headers.end() && te->second.find("chunked") != std::string::npos) {
    std::string body;
    size_t p = body_start;
    while (true) {
      const size_t le = buf.find("\r\n", p);
      if (le == std::string::npos) return std::nullopt;
      const size_t n = std::stoul(buf.substr(p, le - p), nullptr, 16);
      if (n == 0) {
        const size_t trailer = buf.find("\r\n", le + 2);
        if (trailer == std::string::npos) return std::nullopt;
        buf.erase(0, trailer + 2);
        m.body = body;
        return m;
      }
      if (buf.size() < le + 2 + n + 2) return std::nullopt;
      body.append(buf, le + 2, n);
      p = le + 2 + n + 2;
    }
  }
  size_t len = 0;
  if (auto cl = m.headers.find("content-length"); cl != m.headers.end()) len = std::stoul(cl->second);
  else if (!request && m.start.size() >= 12 && (m.start.compare(9, 3, "204") == 0 || m.start.compare(9, 3, "304") == 0)) len = 0;
  if (buf.size() < body_start + len) return std::nullopt;
  m.body = buf.substr(body_start, len);
  buf.erase(0, body_start + len);
  return m;
}

bool looks_like_request(const std::string& b) {
  for (const char* m : {"GET ", "POST ", "PUT ", "PATCH ", "DELETE ", "HEAD ", "OPTIONS "})
    if (b.rfind(m, 0) == 0) return true;
  return false;
}

struct Stream {
  std::string out, in;  // bytes written and read, not yet parsed
  std::deque<Message> requests;
  bool http = false, postgres = false, other = false, pg_started = false;
  bool pg_asked_encryption = false;  // an SSL or GSSAPI request went first; the server's one-byte answer decides
  bool adopted = false;  // already open when first seen: no startup message, maybe mid-exchange
  bool seen_write = false;
  uint32_t expect_out = 0, expect_in = 0;  // the offset the next chunk must have (0: a new call)
};

std::map<std::tuple<uint32_t, uint64_t, int>, Stream> streams;  // (pid, stream, tls?) -> state
std::map<std::pair<uint32_t, uint64_t>, uint16_t> fd_port;      // (pid, fd) -> the port connected to
std::map<std::pair<uint32_t, uint64_t>, std::string> fd_addr;  // (pid, fd) -> the address connected to
std::set<std::pair<uint32_t, uint64_t>> adopted_fds;             // (pid, fd): open before it was seen
long long tls_hellos = 0;
std::string last_server_name;  // for the self-test

void emit_http(const Event& e, Message& req, Message& resp, bool tls) {
  std::string method = req.start.substr(0, req.start.find(' '));
  std::string target = req.start.substr(method.size() + 1);
  target = target.substr(0, target.rfind(' '));
  const std::string path = target.substr(0, target.find('?'));
  json query = json::object();
  if (const auto q = target.find('?'); q != std::string::npos) {
    std::string qs = target.substr(q + 1);
    size_t p = 0;
    while (p <= qs.size()) {
      const size_t amp = std::min(qs.find('&', p), qs.size());
      const std::string kv = qs.substr(p, amp - p);
      if (!kv.empty()) query[kv.substr(0, kv.find('='))] = kv.find('=') == std::string::npos ? "" : kv.substr(kv.find('=') + 1);
      p = amp + 1;
    }
  }
  int status = 0;
  if (resp.start.size() >= 12) status = std::atoi(resp.start.substr(9, 3).c_str());
  json rh = json::object(), sh = json::object();
  for (const auto& [k, v] : req.headers) rh[k] = v;
  for (const auto& [k, v] : resp.headers) sh[k] = v;
  json line = {{"kind", "http"}, {"via", tls ? "tls" : "socket"}, {"process", process_of(e)}, {"started", iso(req.ts)},
               {"duration_ms", static_cast<double>(resp.ts - req.ts) / 1e6}, {"method", method}, {"path", path}, {"query", query},
               {"request", {{"headers", rh}, {"body", body_json(req.body, req.headers)}}},
               {"response", {{"status", status}, {"headers", sh}, {"body", body_json(resp.body, resp.headers)}}}};
  if (!selftest_mode) std::cout << line.dump() << "\n";
  ++exchanges;
}

// The Postgres wire protocol, the frontend's side: simple queries ('Q') and parsed statements ('P');
// the backend's command tags ('C'). Bound values ('B') aren't copied out: only the statements' text.
void postgres_frontend(const Event& e, Stream& s) {
  std::string& b = s.out;
  // The first messages have no type byte: an SSL or GSSAPI encryption request (8 bytes; libpq sends
  // one first by default) and, once the server refuses it, the startup message. Taking the request
  // for the startup message read the startup as a typed message and lost every query after it.
  while (!s.pg_started) {
    if (b.size() < 8) return;
    const uint32_t len = ntohl(*reinterpret_cast<const uint32_t*>(b.data()));
    const uint32_t code = ntohl(*reinterpret_cast<const uint32_t*>(b.data() + 4));
    if (len < 8 || len > 65536) {
      ++desyncs;
      b.clear();
      s.postgres = false, s.other = true;
      return;
    }
    if (b.size() < len) return;
    b.erase(0, len);
    if (code == 80877103 || code == 80877104) {  // SSLRequest, GSSENCRequest
      s.pg_asked_encryption = true;
      continue;
    }
    if (code == 80877102) {  // CancelRequest: nothing follows on this connection
      b.clear();
      return;
    }
    s.pg_started = true;  // the startup message (protocol 3.0)
  }
  while (b.size() >= 5) {
    const char type = b[0];
    const uint32_t len = ntohl(*reinterpret_cast<const uint32_t*>(b.data() + 1));
    if (len < 4 || len > (64u << 20)) {
      ++desyncs;
      b.clear();
      return;
    }
    if (b.size() < 1 + len) return;
    std::string payload = b.substr(5, len - 4);
    if (type == 'Q' || type == 'P') {
      std::string q = type == 'Q' ? payload.substr(0, payload.find('\0')) : [&] {
        const size_t nul = payload.find('\0');
        const std::string rest = payload.substr(nul + 1);
        return rest.substr(0, rest.find('\0'));
      }();
      if (!selftest_mode) std::cout << json({{"kind", "sql"}, {"process", process_of(e)}, {"started", iso(e.ts)}, {"message", type == 'Q' ? "query" : "parse"},
                         {"query", q}})
                       .dump()
                << "\n";
      ++sql_messages;
      last_sql = q;
    }
    b.erase(0, 1 + len);
  }
}

void on_data(const Event& e) {
  const bool tls = e.kind == K_TLS_WRITE || e.kind == K_TLS_READ;
  const bool write = e.kind == K_TLS_WRITE || e.kind == K_SOCK_SEND;
  Stream& s = streams[{e.pid, e.stream, tls ? 1 : 0}];
  if (!tls && adopted_fds.count({e.pid, e.stream})) {
    // A connection already open when first seen: start at the next exchange this end writes (a read
    // before it is the end of one whose request wasn't seen).
    adopted_fds.erase({e.pid, e.stream});
    s = Stream{};
    s.adopted = true;
  }
  if (s.adopted && !write && !s.seen_write) return;
  if (write) s.seen_write = true;
  std::string& buf = write ? s.out : s.in;
  uint32_t& expect = write ? s.expect_out : s.expect_in;
  if (e.offset != expect && e.offset != 0) {  // a chunk went missing (the ring buffer was full)
    ++desyncs;
    s = Stream{};
    return;
  }
  // A descriptor number is reused: a stream marked "not read" (DNS over UDP, ciphertext) that now
  // starts an HTTP request is a new conversation.
  if (s.other && write && e.offset == 0 && looks_like_request(std::string(reinterpret_cast<const char*>(e.data), std::min<uint32_t>(e.len, 16)))) {
    s = Stream{};
  }
  buf.append(reinterpret_cast<const char*>(e.data), e.len);
  expect = e.offset + e.len >= e.total ? 0 : e.offset + e.len;
  if (expect != 0) return;  // the rest of this call's chunks are on their way
  if (!tls && write && !s.http && !s.postgres && !s.other) {
    // The hello opening a TLS connection, in the clear on the socket whatever encrypts the rest: the
    // server name names the connection (its plaintext comes from the TLS library's probes, if any).
    optum_observe::ClientHello hello;
    const auto r = optum_observe::read_client_hello(s.out, hello);
    if (r == optum_observe::HelloRead::need_more && !s.out.empty()) return;
    if (r == optum_observe::HelloRead::ok) {
      ++tls_hellos;
      // Its TLS library is loaded by now, if it wasn't when the process was first seen (a library
      // imported late): probe it, for the connections after this one.
      if (probe_tls_of) probe_tls_of(static_cast<pid_t>(e.pid));
      last_server_name = hello.server_name;
      json line = {{"kind", "tls_hello"}, {"process", process_of(e)}, {"at", iso(e.ts)}, {"server_name", hello.server_name}};
      if (!hello.alpn.empty()) line["alpn"] = hello.alpn;
      if (auto a = fd_addr.find({e.pid, e.stream}); a != fd_addr.end()) line["address"] = a->second;
      if (auto pt = fd_port.find({e.pid, e.stream}); pt != fd_port.end()) line["port"] = pt->second;
      if (!selftest_mode) std::cout << line.dump() << "\n";
      s.other = true;  // the rest is ciphertext here
      s.out.clear(), s.in.clear();
      return;
    }
  }
  if (!s.http && !s.postgres && !s.other) {
    if (write && looks_like_request(s.out)) s.http = true;
    else if (s.adopted && write && s.out.size() >= 5 && (s.out[0] == 'Q' || s.out[0] == 'P') &&
             ntohl(*reinterpret_cast<const uint32_t*>(s.out.data() + 1)) >= 4 && ntohl(*reinterpret_cast<const uint32_t*>(s.out.data() + 1)) < (64u << 20))
      s.postgres = true, s.pg_started = true;  // an open Postgres connection: typed messages from the first byte
    else if (!tls && fd_port[{e.pid, e.stream}] == 5432) s.postgres = true, s.pg_started = s.pg_started || s.adopted;
    else if (!tls && write && s.out.size() >= 8) {
      // A startup message, or an encryption request, by its protocol code (any port).
      const uint32_t code = ntohl(*reinterpret_cast<const uint32_t*>(s.out.data() + 4));
      if (code == 196608 || ((code == 80877103 || code == 80877104) && ntohl(*reinterpret_cast<const uint32_t*>(s.out.data())) == 8)) s.postgres = true;
      else if (s.out.size() + s.in.size() > 64) s.other = true;
    }
    else if (s.out.size() + s.in.size() > 64) s.other = true;  // ciphertext under a TLS library, or a protocol not read
  }
  if (s.postgres) {
    if (write) {
      postgres_frontend(e, s);
    } else {
      // The answer to an encryption request: 'S' or 'G' and the rest is ciphertext here (read it
      // through the TLS library's probes); 'N' and the startup message follows in the clear.
      if (s.pg_asked_encryption && !s.pg_started && !s.in.empty() && (s.in[0] == 'S' || s.in[0] == 'G')) s.postgres = false, s.other = true;
      s.in.clear();  // the backend's rows aren't copied out
    }
    return;
  }
  if (!s.http) {
    if (s.other) s.out.clear(), s.in.clear();
    return;
  }
  if (write)
    while (auto m = take_http(s.out, true, e.ts)) s.requests.push_back(std::move(*m));
  else
    while (!s.requests.empty())
      if (auto m = take_http(s.in, false, e.ts)) {
        emit_http(e, s.requests.front(), *m, tls);
        s.requests.pop_front();
      } else {
        break;
      }
}

// ---------------------------------------------------------------------------------------- files
//
// The files a process reads, writes, renames and deletes: a CSV exported and uploaded, a report
// written each night, a drop folder. Paths only, never contents. The system's own files (libraries,
// /proc, a language's caches) are left out; each process's read or write of a path is reported once.

long long file_events = 0;
std::set<std::tuple<uint32_t, std::string, std::string>> files_seen;  // (pid, op, path)

bool system_file(const std::string& p) {
  for (const char* pre : {"/proc/", "/sys/", "/dev/", "/usr/", "/lib/", "/lib64/", "/bin/", "/sbin/", "/etc/", "/run/", "/var/lib/",
                          "/var/cache/", "/snap/"})
    if (p.starts_with(pre)) return true;
  for (const char* in : {"/site-packages/", "/dist-packages/", "/__pycache__/", "/node_modules/", "/.cache/"})
    if (p.find(in) != std::string::npos) return true;
  for (const char* ext : {".pyc", ".so", ".py", ".js", ".mjs", ".pth"})
    if (p.size() > std::strlen(ext) && p.compare(p.size() - std::strlen(ext), std::strlen(ext), ext) == 0) return true;
  return p == "/" || p == "." || p.empty();
}

std::string path_of(const Event& e, const char* raw, size_t max, bool relative_to_cwd) {
  std::string p(raw, strnlen(raw, max));
  if (!p.empty() && p[0] != '/' && relative_to_cwd) {  // relative: from the process's working directory
    char cwd[1024];
    const ssize_t n = readlink(("/proc/" + std::to_string(e.pid) + "/cwd").c_str(), cwd, sizeof cwd - 1);
    if (n > 0) p = std::string(cwd, static_cast<size_t>(n)) + "/" + p;
  }
  return p;
}

void on_file(const Event& e) {
  const char* d = reinterpret_cast<const char*>(e.data);
  json line = {{"kind", "file"}, {"process", process_of(e)}, {"at", iso(e.ts)}};
  if (e.kind == K_OPEN) {
    const uint64_t flags = e.stream;
    if (flags & 0200000) return;  // O_DIRECTORY: a listing, not a file
    const bool write = (flags & 3) != 0 || (flags & (0100 | 01000 | 02000));  // O_WRONLY/O_RDWR, O_CREAT, O_TRUNC, O_APPEND
    const std::string path = path_of(e, d, kPathCopy, e.offset == static_cast<uint32_t>(-100));  // AT_FDCWD
    if (system_file(path)) return;
    const std::string op = write ? "write" : "read";
    if (!files_seen.insert({e.pid, op, path}).second) return;
    line["op"] = op;
    line["path"] = path;
  } else if (e.kind == K_RENAME) {
    const std::string from = path_of(e, d, kPathCopy, true), to = path_of(e, d + kPathCopy, kPathCopy, true);
    if (system_file(from) && system_file(to)) return;
    line["op"] = "rename";
    line["path"] = from;
    line["to"] = to;
  } else {
    const std::string path = path_of(e, d, kPathCopy, true);
    if (system_file(path)) return;
    line["op"] = "delete";
    line["path"] = path;
  }
  ++file_events;
  last_file_ops.push_back(line["op"].get<std::string>());
  if (!selftest_mode) std::cout << line.dump() << "\n";
}

int on_event(void*, void* data, size_t) {
  const Event& e = *static_cast<const Event*>(data);
  ++events_seen;
  ++by_kind[kind_name(e.kind)];
  switch (e.kind) {
    case K_CONNECT: {
      char addr[64] = "";
      if (e.family == AF_INET) inet_ntop(AF_INET, e.addr, addr, sizeof addr);
      else if (e.family == AF_INET6) inet_ntop(AF_INET6, e.addr, addr, sizeof addr);
      else break;
      fd_port[{e.pid, e.stream}] = e.port;
      fd_addr[{e.pid, e.stream}] = addr;
      streams.erase({e.pid, e.stream, 0});  // a new connection on this descriptor: whatever was on it before (a DNS socket) is gone
      std::cout << json({{"kind", "connect"}, {"process", process_of(e)}, {"at", iso(e.ts)}, {"address", addr}, {"port", e.port}}).dump() << "\n";
      break;
    }
    case K_ADOPT: {
      // A connection open before it was seen: its peer, for naming its stream (not reported as a
      // connect: a server's accepted connections are adopted too, their peer being the client).
      char addr[64] = "";
      if (e.family == AF_INET) inet_ntop(AF_INET, e.addr, addr, sizeof addr);
      else if (e.family == AF_INET6) inet_ntop(AF_INET6, e.addr, addr, sizeof addr);
      fd_port[{e.pid, e.stream}] = e.port;
      fd_addr[{e.pid, e.stream}] = addr;
      adopted_fds.insert({e.pid, e.stream});
      ++adopted;
      break;
    }
    case K_EXEC:
      procs.erase(e.pid);  // a new program in this pid (process_of probes its OpenSSL)
      std::cout << json({{"kind", "exec"}, {"process", process_of(e)}, {"at", iso(e.ts)},
                         {"file", std::string(reinterpret_cast<const char*>(e.data), strnlen(reinterpret_cast<const char*>(e.data), e.len))}})
                       .dump()
                << "\n";
      break;
    case K_OPEN:
    case K_RENAME:
    case K_UNLINK:
      on_file(e);
      break;
    default:
      on_data(e);
  }
  return 0;
}

uint64_t cgroup_id(const std::string& path) {
  struct stat st {};
  if (stat(path.c_str(), &st) != 0) return 0;
  return st.st_ino;  // a cgroup v2 directory's inode is its id
}

void usage() {
  std::cerr << "usage: optum-observe [--comm NAME]... [--cgroup NAME=PATH]... [--libssl PATH]... [--seconds N]\n"
               "                     [--made-by | --made-by-only] [--python PATH]... [--node PATH]... [--php FILE]...\n"
               "                     [--native PATH]... [--calls | --calls-only] [-- COMMAND...]\n"
               "  Scope (default-deny): processes named NAME, and the cgroups (containers) at PATH.\n"
               "  --libssl: the OpenSSL libraries to probe (default /lib/x86_64-linux-gnu/libssl.so.3; a container's\n"
               "            own is /proc/<pid>/root/usr/lib/x86_64-linux-gnu/libssl.so.3).\n"
               "  --made-by: also who made each request, in the program's own language (made_by.hpp); --made-by-only:\n"
               "            that layer alone. --python: a file holding CPython 3.12's frame evaluation (default\n"
               "            /usr/bin/python3.12; a container's through /proc/<pid>/root/...). --node: a Node binary\n"
               "            (an official build: its symbols and V8 metadata), one per build in use. --php: a PHP build's\n"
               "            offsets (Core/observe/lang/php/php_offsets.py ROOT > FILE), one per build, in order.\n"
               "            --native: a native program (Go, C, C++, Rust) whose frames are named from its symbols and\n"
               "            debug information; a Go program's TLS is read at crypto/tls.(*Conn).Write.\n"
               "  --calls: which function called which, counted in the kernel (calls.hpp); --calls-only: that layer alone.\n"
               "  -- COMMAND: run it (as the user who ran sudo), observe its process tree (calls layer), stop when it ends.\n"
               "  Writes JSON lines to standard output only: plaintext. Pipe it to the converter.\n";
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> comms, libssl, python, node, native;
  std::vector<nlohmann::json> php;
  bool made_by = false, layer1 = true, calls = false;
  std::vector<std::string> command;  // after --: run it, observe its process tree (the calls layer), stop when it ends
  std::vector<std::pair<std::string, std::string>> cgroups;
  double seconds = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) {
        usage();
        exit(2);
      }
      return argv[++i];
    };
    if (a == "--selftest") {
      selftest_mode = true;
      continue;
    }
    if (a == "--identify" && i + 1 < argc) {
      // A process's identity, as the observer records it: no eBPF, no privileges (for its own user's processes).
      const pid_t pid = static_cast<pid_t>(std::stol(argv[i + 1]));
      const std::string prog = program_of(static_cast<uint32_t>(pid));
      json out = optum_observe::identity_of(pid, prog);
      if (!prog.empty()) out["program"] = prog;
      std::cout << out.dump() << "\n";
      return 0;
    }
    if (a == "--tls-files" && i + 1 < argc) {
      // The files of a process the TLS probes would go on (no eBPF, no privileges, for its own user's processes).
      std::cout << json(optum_observe::tls_files_of(static_cast<pid_t>(std::stol(argv[i + 1])))).dump() << "\n";
      return 0;
    }
    if (a == "--read-hello") {
      // A connection's first written bytes on standard input: its TLS hello, read as the observer does.
      // No eBPF, no privileges: for testing the reader against hellos real TLS libraries make.
      std::string in((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
      optum_observe::ClientHello h;
      const auto r = optum_observe::read_client_hello(in, h);
      std::cout << json({{"result", r == optum_observe::HelloRead::ok ? "ok" : r == optum_observe::HelloRead::need_more ? "need_more" : "not_tls"},
                         {"server_name", h.server_name}, {"alpn", h.alpn}}).dump() << "\n";
      return 0;
    }
    if (a == "--comm") comms.push_back(next());
    else if (a == "--libssl") libssl.push_back(next());
    else if (a == "--seconds") seconds = std::stod(next());
    else if (a == "--") {
      for (++i; i < argc; ++i) command.push_back(argv[i]);
      break;
    }
    else if (a == "--calls") calls = true;
    else if (a == "--calls-only") calls = true, layer1 = false;
    else if (a == "--made-by") made_by = true;
    else if (a == "--made-by-only") made_by = true, layer1 = false;
    else if (a == "--python") python.push_back(next());
    else if (a == "--node") node.push_back(next());
    else if (a == "--native") native.push_back(next());
    else if (a == "--php") {
      std::ifstream f(next());
      nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
      if (j.is_discarded()) {
        std::cerr << "optum-observe: --php: not a JSON file of offsets\n";
        return 2;
      }
      php.push_back(j);
    }
    else if (a == "--v8-offsets") {  // a Node binary's V8 offsets, as the made-by layer reads them (no eBPF)
      std::cout << optum_observe::v8_offsets(next()).dump() << "\n";
      return 0;
    }
    else if (a == "--cgroup") {
      const std::string v = next();
      const auto eq = v.find('=');
      cgroups.emplace_back(eq == std::string::npos ? v : v.substr(0, eq), eq == std::string::npos ? v : v.substr(eq + 1));
    } else {
      usage();
      return a == "-h" || a == "--help" ? 0 : 2;
    }
  }
  if (selftest_mode) comms = {"optumselftest"};  // only the self-test's own child is in scope
  if (comms.empty() && cgroups.empty() && command.empty()) {
    std::cerr << "optum-observe: give a scope (--comm, --cgroup): nothing is observed outside it\n";
    return 2;
  }
  if (libssl.empty()) libssl.push_back("/lib/x86_64-linux-gnu/libssl.so.3");

  struct timespec rt {}, mono {};
  clock_gettime(CLOCK_REALTIME, &rt);
  clock_gettime(CLOCK_MONOTONIC, &mono);
  wall_offset = (static_cast<double>(rt.tv_sec) + rt.tv_nsec / 1e9) - (static_cast<double>(mono.tv_sec) + mono.tv_nsec / 1e9);

  libbpf_set_print([](enum libbpf_print_level level, const char* fmt, va_list args) -> int {
    return level == LIBBPF_DEBUG ? 0 : vfprintf(stderr, fmt, args);
  });
  // --selftest: a connection opened before the probes are loaded, as a long-lived pool's is: its
  // traffic must still be read (adopted at its first write).
  int pre_srv = -1, pre_cli = -1;
  if (selftest_mode) {
    pre_srv = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in pa{};
    pa.sin_family = AF_INET;
    pa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t palen = sizeof pa;
    if (pre_srv < 0 || bind(pre_srv, reinterpret_cast<sockaddr*>(&pa), sizeof pa) != 0 || listen(pre_srv, 1) != 0 ||
        getsockname(pre_srv, reinterpret_cast<sockaddr*>(&pa), &palen) != 0 || (pre_cli = socket(AF_INET, SOCK_STREAM, 0)) < 0 ||
        connect(pre_cli, reinterpret_cast<sockaddr*>(&pa), sizeof pa) != 0) {
      std::cerr << "optum-observe --selftest: no connection opened before loading: " << strerror(errno) << "\n";
      return 1;
    }
  }
  observe_bpf* skel = observe_bpf__open_and_load();
  if (!skel) {
    std::cerr << "optum-observe: couldn't load the eBPF programs (" << strerror(errno) << "); it needs CAP_BPF and CAP_PERFMON\n";
    return 1;
  }
  const uint8_t one = 1;
  for (const auto& c : comms) {
    char key[16] = {};
    strncpy(key, c.c_str(), sizeof key - 1);
    bpf_map__update_elem(skel->maps.scope_comm, key, sizeof key, &one, sizeof one, BPF_ANY);
  }
  for (const auto& [name, path] : cgroups) {
    const uint64_t id = cgroup_id(path);
    if (!id) {
      std::cerr << "optum-observe: no cgroup at " << path << "\n";
      return 2;
    }
    cgroup_names[id] = name;
    bpf_map__update_elem(skel->maps.scope_cgroup, &id, sizeof id, &one, sizeof one, BPF_ANY);
  }
  std::vector<bpf_link*> links;
  auto attach_tp = [&](bpf_program* p) {
    bpf_link* l = bpf_program__attach(p);
    if (!l) std::cerr << "optum-observe: couldn't attach " << bpf_program__name(p) << "\n";
    else links.push_back(l);
  };
  // Every syscall through the generic entry and exit (dispatched by number in the kernel side), and
  // program starts.
  if (layer1) {
    attach_tp(skel->progs.sys_enter_all);
    attach_tp(skel->progs.sys_exit_all);
    attach_tp(skel->progs.tp_exec);
  }
  int tls_attached = 0;
  std::set<std::pair<dev_t, ino_t>> tls_files;  // each file probed once, whatever path reaches it
  auto attach_tls = [&](const std::string& lib, bool quiet) {
    struct stat st {};
    if (::stat(lib.c_str(), &st) != 0) {
      if (!quiet) std::cerr << "optum-observe: no TLS library at " << lib << "\n";
      return;
    }
    if (!tls_files.insert({st.st_dev, st.st_ino}).second) return;
    struct P {
      bpf_program* prog;
      const char* func;
      bool ret;
    };
    const P probes[] = {{skel->progs.ssl_write, "SSL_write", false},           {skel->progs.ssl_write_ex, "SSL_write_ex", false},
                        {skel->progs.ssl_read_enter, "SSL_read", false},      {skel->progs.ssl_read_exit, "SSL_read", true},
                        {skel->progs.ssl_read_ex_enter, "SSL_read_ex", false}, {skel->progs.ssl_read_ex_exit, "SSL_read_ex", true}};
    int here = 0;
    for (const auto& p : probes) {
      LIBBPF_OPTS(bpf_uprobe_opts, o, .retprobe = p.ret, .func_name = p.func);
      bpf_link* l = bpf_program__attach_uprobe_opts(p.prog, -1, lib.c_str(), 0, &o);
      if (!l) continue;  // an older OpenSSL has no _ex: the others still count
      links.push_back(l);
      ++tls_attached, ++here;
    }
    if (here == 0 && !quiet) std::cerr << "optum-observe: couldn't probe OpenSSL in " << lib << "\n";
    if (here > 0) std::cerr << "optum-observe: TLS probes on " << lib << "\n";
  };
  const std::vector<std::string> all_libssl = libssl;
  if (!layer1) libssl.clear();
  for (const auto& lib : libssl) attach_tls(lib, false);
  probe_tls_of = [&](pid_t pid) {
    for (const auto& f : optum_observe::tls_files_of(pid)) attach_tls(f, true);
  };
  // Processes in scope already running: their OpenSSL now, before they next send.
  {
    std::set<uint64_t> cg_ids;
    for (const auto& [id, name] : cgroup_names) cg_ids.insert(id);
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/proc", ec)) {
      const std::string name = entry.path().filename().string();
      if (name.empty() || !std::all_of(name.begin(), name.end(), ::isdigit)) continue;
      const pid_t pid = static_cast<pid_t>(std::stol(name));
      const std::string comm = optum_observe::stat_of(pid).comm;
      bool in = std::find(comms.begin(), comms.end(), comm) != comms.end();
      if (!in && !cg_ids.empty()) {
        const std::string cg = optum_observe::started_in(pid).value("cgroup", "");
        struct stat st {};
        in = !cg.empty() && ::stat(("/sys/fs/cgroup" + cg).c_str(), &st) == 0 && cg_ids.count(st.st_ino);
      }
      if (in && layer1) probe_tls_of(pid);
    }
  }
  ring_buffer* rb = ring_buffer__new(bpf_map__fd(skel->maps.events), on_event, nullptr, nullptr);
  if (!rb) {
    std::cerr << "optum-observe: no ring buffer\n";
    return 1;
  }
  if (calls) {
    optum_observe::CallsOptions co;
    co.comms = comms;
    for (const auto& [id, name] : cgroup_names) co.cgroups.push_back(id);
    co.python = python.empty() ? std::vector<std::string>{"/usr/bin/python3.12"} : python;
    co.node = node;
    if (!optum_observe::calls_start(co, &rb)) return 1;
  }
  if (made_by) {
    optum_observe::MadeByOptions mo;
    mo.comms = comms;
    for (const auto& [id, name] : cgroup_names) mo.cgroups.push_back(id);
    mo.python = python.empty() ? std::vector<std::string>{"/usr/bin/python3.12"} : python;
    mo.node = node;
    mo.php = php;
    mo.libssl = all_libssl;
    mo.native = native;
    if (!optum_observe::made_by_start(mo, &rb)) return 1;
  }
  if (selftest_mode) {
    // A child named "optumselftest" sends a UDP packet (as a DNS lookup does), closes it, then opens a
    // TCP connection that gets the same descriptor number, and makes one HTTP request of a server here.
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    socklen_t alen = sizeof a;
    if (srv < 0 || bind(srv, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(srv, 3) != 0 ||
        getsockname(srv, reinterpret_cast<sockaddr*>(&a), &alen) != 0) {
      std::cerr << "optum-observe --selftest: no local server: " << strerror(errno) << "\n";
      return 1;
    }
    const pid_t child = fork();
    if (child == 0) {
      prctl(PR_SET_NAME, "optumselftest", 0, 0, 0);
      usleep(200000);
      int u = socket(AF_INET, SOCK_DGRAM, 0);
      sockaddr_in d{};
      d.sin_family = AF_INET;
      d.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      d.sin_port = htons(9);
      char junk[100];
      memset(junk, 0x55, sizeof junk);
      sendto(u, junk, sizeof junk, 0, reinterpret_cast<sockaddr*>(&d), sizeof d);
      close(u);
      int t = socket(AF_INET, SOCK_STREAM, 0);  // the same descriptor number, most likely
      if (connect(t, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) _exit(3);
      const char req[] = "GET /optum/selftest?x=1 HTTP/1.1\r\nHost: selftest.invalid\r\nContent-Length: 0\r\n\r\n";
      send(t, req, sizeof req - 1, 0);
      char buf[256];
      recv(t, buf, sizeof buf, 0);
      close(t);
      // Then the Postgres wire protocol on an ordinary port, as libpq starts it: an SSL request, the
      // server's refusal ('N'), the startup message, and one simple query.
      int pg = socket(AF_INET, SOCK_STREAM, 0);
      if (connect(pg, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) _exit(5);
      auto put32 = [](std::string& o, uint32_t v) { v = htonl(v); o.append(reinterpret_cast<const char*>(&v), 4); };
      std::string ssl;
      put32(ssl, 8), put32(ssl, 80877103);
      send(pg, ssl.data(), ssl.size(), 0);
      recv(pg, buf, 1, 0);
      const std::string params("user\0optum\0\0", 12);
      std::string startup;
      put32(startup, static_cast<uint32_t>(8 + params.size())), put32(startup, 196608);
      startup += params;
      send(pg, startup.data(), startup.size(), 0);
      const std::string sql("select 42\0", 10);
      std::string q("Q");
      put32(q, static_cast<uint32_t>(4 + sql.size()));
      q += sql;
      send(pg, q.data(), q.size(), 0);
      recv(pg, buf, sizeof buf, 0);
      close(pg);
      // Then the hello opening a TLS connection, sent with write() (as OpenSSL, Go and Node send): the
      // server name must be read from it.
      int th = socket(AF_INET, SOCK_STREAM, 0);
      if (connect(th, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) _exit(6);
      {
        const std::string name = "selftest.example";
        std::string ext;  // server_name: list length, type 0, name length, name
        const auto put16 = [](std::string& o, size_t v) { o.push_back(static_cast<char>(v >> 8)), o.push_back(static_cast<char>(v & 0xFF)); };
        put16(ext, 0), put16(ext, 5 + name.size()), put16(ext, 3 + name.size()), ext.push_back(0), put16(ext, name.size()), ext += name;
        std::string body;
        put16(body, 0x0303), body.append(32, '\0'), body.push_back(0);  // version, random, no session id
        put16(body, 2), put16(body, 0x1301), body.push_back(1), body.push_back(0);  // one cipher suite, no compression
        put16(body, ext.size()), body += ext;
        std::string hs("\x01", 1);
        hs.push_back(0), put16(hs, body.size()), hs += body;
        std::string rec("\x16\x03\x01", 3);
        put16(rec, hs.size()), rec += hs;
        if (write(th, rec.data(), rec.size()) < 0) _exit(7);
      }
      recv(th, buf, 1, 0);
      close(th);
      // Then a request on the connection opened before the probes were loaded.
      {
        const char preq[] = "GET /optum/adopted HTTP/1.1\r\nHost: selftest.invalid\r\nContent-Length: 0\r\n\r\n";
        if (write(pre_cli, preq, sizeof preq - 1) < 0) _exit(8);
        recv(pre_cli, buf, sizeof buf, 0);
        close(pre_cli);
      }
      // Then a file, as an export is written: created, renamed into place, deleted.
      const std::string tmp = "/tmp/optum-selftest-" + std::to_string(getpid()) + ".csv.part";
      const std::string done = "/tmp/optum-selftest-" + std::to_string(getpid()) + ".csv";
      if (FILE* f = fopen(tmp.c_str(), "w")) fputs("id,total\n1,10\n", f), fclose(f);
      rename(tmp.c_str(), done.c_str());
      unlink(done.c_str());
      _exit(u == t ? 0 : 4);  // 0: the descriptor was reused, the case being tested
    }
    int c = accept(srv, nullptr, nullptr);
    char rbuf[512];
    recv(c, rbuf, sizeof rbuf, 0);
    const char resp[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nContent-Type: text/plain\r\n\r\nok";
    send(c, resp, sizeof resp - 1, 0);
    close(c);
    int pc = accept(srv, nullptr, nullptr);
    char pbuf[256];
    recv(pc, pbuf, 8, MSG_WAITALL);  // the SSL request
    send(pc, "N", 1, 0);
    size_t got = 0;
    const size_t want = 8 + 12 + 1 + 4 + 10;  // the startup message and the query
    while (got < want) {
      const ssize_t n = recv(pc, pbuf, sizeof pbuf, 0);
      if (n <= 0) break;
      got += static_cast<size_t>(n);
    }
    send(pc, "Z", 1, 0);
    close(pc);
    int hc = accept(srv, nullptr, nullptr);
    recv(hc, pbuf, sizeof pbuf, 0);
    send(hc, "x", 1, 0);
    close(hc);
    {
      int ac = accept(pre_srv, nullptr, nullptr);
      recv(ac, rbuf, sizeof rbuf, 0);
      send(ac, resp, sizeof resp - 1, 0);
      close(ac);
      close(pre_srv);
    }
    close(srv);
    int status = 0;
    waitpid(child, &status, 0);
    for (int i = 0; i < 15 && (exchanges < 2 || sql_messages == 0 || file_events < 3 || tls_hellos == 0); ++i) ring_buffer__poll(rb, 200);
    const bool reused = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    const bool files_ok = last_file_ops == std::vector<std::string>{"write", "rename", "delete"};
    const bool hello_ok = tls_hellos == 1 && last_server_name == "selftest.example";
    const bool ok = exchanges == 2 && adopted == 1 && sql_messages == 1 && last_sql == "select 42" && files_ok && hello_ok;
    std::cerr << "optum-observe --selftest: " << (ok ? "ok" : "FAIL") << ": " << exchanges
              << " HTTP exchanges captured over plain sockets (want 2: one on a connection opened before loading, adopted: "
              << adopted << ", want 1); the descriptor " << (reused ? "was" : "wasn't")
              << " reused after a UDP send; " << sql_messages << " SQL statement after an SSL request was refused (want 1: \"select 42\", got \""
              << last_sql << "\"); files: ";
    for (const auto& op : last_file_ops) std::cerr << op << " ";
    std::cerr << "(want write rename delete); TLS hello through write(): \"" << last_server_name
              << "\" (want \"selftest.example\"); streams desynced: " << desyncs << "; events by kind:";
    for (const auto& [k, n] : by_kind) std::cerr << " " << k << "=" << n;
    std::cerr << "\n";
    {
      static const char* what[] = {"dropped (ring full)", "bytes not copied", "opens in scope", "their returns", "opens emitted",
                                   "writes in scope", "writes on a known socket", "sockets noted at connect", "connections adopted"};
      std::cerr << "optum-observe --selftest: in the kernel:";
      for (uint32_t k = 0; k < 9; ++k) {
        uint64_t v = 0;
        bpf_map__lookup_elem(skel->maps.stats, &k, sizeof k, &v, sizeof v, 0);
        std::cerr << " " << what[k] << "=" << v << (k < 8 ? ";" : "\n");
      }
    }
    ring_buffer__free(rb);
    for (auto* l : links) bpf_link__destroy(l);
    observe_bpf__destroy(skel);
    return ok ? 0 : 1;
  }
  signal(SIGINT, [](int) { stop = 1; });
  signal(SIGTERM, [](int) { stop = 1; });
  std::cerr << "optum-observe: attached (" << links.size() << " probes, " << tls_attached << " on TLS libraries); scope: "
            << comms.size() << " process names, " << cgroups.size() << " cgroups. Ctrl-C to stop.\n";
  // -- COMMAND: started once its process is in scope (a pipe holds it until then), as the user who
  // ran sudo (the observer's privileges stay here); the observation ends when it does.
  pid_t child = -1;
  if (!command.empty()) {
    int go[2];
    if (pipe(go) != 0) return 1;
    child = fork();
    if (child == 0) {
      close(go[1]);
      char c;
      if (read(go[0], &c, 1) != 1) _exit(127);
      close(go[0]);
      if (getuid() == 0) {
        if (const char* su = getenv("SUDO_UID")) {
          const uid_t uid = static_cast<uid_t>(std::stoul(su));
          const gid_t gid = getenv("SUDO_GID") ? static_cast<gid_t>(std::stoul(getenv("SUDO_GID"))) : uid;
          const passwd* pw = getpwuid(uid);
          if ((pw ? initgroups(pw->pw_name, gid) : setgroups(0, nullptr)) != 0 || setgid(gid) != 0 || setuid(uid) != 0) _exit(126);
        }
      }
      dup2(2, 1);  // the observer's standard output is its data: the command's own output goes to standard error
      std::vector<char*> av;
      for (auto& x : command) av.push_back(x.data());
      av.push_back(nullptr);
      execvp(av[0], av.data());
      std::cerr << "optum-observe: couldn't run " << command[0] << ": " << strerror(errno) << "\n";
      _exit(127);
    }
    close(go[0]);
    if (calls) optum_observe::calls_scope_pid(static_cast<uint32_t>(child));
    if (write(go[1], "g", 1) != 1) return 1;
    close(go[1]);
  }
  struct timespec start {};
  clock_gettime(CLOCK_MONOTONIC, &start);
  int child_status = 0;
  while (!stop) {
    const int n = ring_buffer__poll(rb, 200);
    if (n < 0 && n != -EINTR) break;
    std::cout.flush();
    if (child > 0 && waitpid(child, &child_status, WNOHANG) == child) {
      std::cerr << "optum-observe: the command ended (" << (WIFEXITED(child_status) ? "exit " + std::to_string(WEXITSTATUS(child_status)) : "signal") << ")\n";
      break;
    }
    if (seconds > 0) {
      struct timespec now {};
      clock_gettime(CLOCK_MONOTONIC, &now);
      if (static_cast<double>(now.tv_sec - start.tv_sec) + (now.tv_nsec - start.tv_nsec) / 1e9 >= seconds) break;
    }
  }
  ring_buffer__consume(rb);
  if (calls) optum_observe::calls_dump();
  uint64_t dropped = 0, not_copied = 0;
  uint32_t k0 = 0, k1 = 1;
  bpf_map__lookup_elem(skel->maps.stats, &k0, sizeof k0, &dropped, sizeof dropped, 0);
  bpf_map__lookup_elem(skel->maps.stats, &k1, sizeof k1, &not_copied, sizeof not_copied, 0);
  json kinds = json::object();
  for (const auto& [k, n] : by_kind) kinds[k] = n;
  json stats = {{"kind", "stats"}, {"events", events_seen}, {"events_by_kind", kinds}, {"http_exchanges", exchanges},
                      {"sql_messages", sql_messages}, {"file_events", file_events}, {"tls_hellos", tls_hellos}, {"events_dropped_ring_full", dropped}, {"bytes_not_copied", not_copied},
                      {"streams_desynced", desyncs}, {"connections_adopted", adopted}};
  if (made_by) stats["made_by"] = optum_observe::made_by_stats();
  if (!selftest_mode) std::cout << stats.dump() << std::endl;
  std::cerr << "optum-observe: " << stats.dump() << "\n";  // also here, so stopping the pipe can't lose it
  ring_buffer__free(rb);
  optum_observe::made_by_stop();
  optum_observe::calls_stop();
  for (auto* l : links) bpf_link__destroy(l);
  observe_bpf__destroy(skel);
  return 0;
}
