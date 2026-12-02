// optum made-by: the observer's made-by events into edges (made_by.hpp). The port of
// Core/observe/made_by/made_by_to_trace.py, with the n8n and PHP layers (made_by_n8n.py, made_by_php.py).
#include "optum/made_by.hpp"

#include <arpa/inet.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <tuple>

#include "optum/ir.hpp"
#include "optum/retention.hpp"

namespace optum {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

using Stack = std::vector<uint64_t>;

std::string b64decode(const std::string& in) {
  static const std::string t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  uint32_t v = 0;
  int bits = 0;
  for (char c : in) {
    const auto p = t.find(c);
    if (p == std::string::npos) continue;  // '=' and anything else
    v = v << 6 | static_cast<uint32_t>(p);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((v >> bits) & 0xFF));
    }
  }
  return out;
}

std::string inet(uint64_t a) {
  in_addr x{};
  x.s_addr = static_cast<uint32_t>(a);
  char buf[INET_ADDRSTRLEN] = "";
  inet_ntop(AF_INET, &x, buf, sizeof buf);
  return buf;
}

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

bool starts(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }

// A path as realpath gives it: symlinks resolved where it exists, normalised where it doesn't (a
// container's path, read on another machine).
std::string real(const std::string& p) {
  std::error_code ec;
  const auto c = fs::weakly_canonical(p, ec);
  return ec ? fs::path(p).lexically_normal().string() : c.string();
}

struct Write {
  std::string lang;
  uint64_t pid, tid, ns, fd, ctx, build;
  uint64_t la, lp, ra, rp;
  bool tls;
  Stack stack;
  std::string raw;
};

struct TlsConn {
  uint64_t fd, la, lp, ra, rp;
};

Stack stack_of(const json& j) {
  Stack s;
  for (const auto& v : j) s.push_back(v.get<uint64_t>());
  return s;
}

// n8n: each step's window from n8n's own event log (n8n.node.started/finished), wall-clock nanoseconds.
struct N8nStep {
  int64_t start, end;
  std::string id;
};

std::vector<N8nStep> n8n_steps(const std::string& path) {
  std::map<std::tuple<std::string, std::string, std::string>, int64_t> started;
  std::vector<N8nStep> out;
  std::ifstream f(path);
  std::string line;
  auto str = [](const json& p, const char* k) { return p.contains(k) && p[k].is_string() ? p[k].get<std::string>() : p.contains(k) ? p[k].dump() : ""; };
  while (std::getline(f, line)) {
    if (line.find("\"n8n.node.") == std::string::npos) continue;
    const json e = json::parse(line, nullptr, false);
    if (e.is_discarded() || !e.is_object()) continue;
    const std::string name = e.value("eventName", "");
    if (name != "n8n.node.started" && name != "n8n.node.finished") continue;
    const auto ts = parse_iso_time(e.value("ts", ""));
    if (!ts) continue;
    const int64_t t = std::llround(*ts * 1000) * 1000000;
    const json p = e.value("payload", json::object());
    const auto key = std::make_tuple(str(p, "executionId"), str(p, "workflowId"), str(p, "nodeName"));
    if (name == "n8n.node.started") {
      started[key] = t;
    } else if (started.count(key)) {
      // The log's times are whole milliseconds: the window widened by one at each end.
      out.push_back({started[key] - 1000000, t + 1000000, "n8n:" + std::get<1>(key) + "/" + std::get<2>(key)});
      started.erase(key);
    }
  }
  std::sort(out.begin(), out.end(), [](const N8nStep& a, const N8nStep& b) { return std::tie(a.start, a.end, a.id) < std::tie(b.start, b.end, b.id); });
  return out;
}

// PHP routers, by the frame that dispatches each request to the application (each checked against the
// framework's own source): the request's handler is the first of the program's own frames below it.
const std::map<std::string, std::string>& php_dispatchers() {
  static const std::map<std::string, std::string> d = {
      {"WP_REST_Server::respond_to_request", "WordPress REST API (WooCommerce's /wp-json/wc/v3)"},
      {"Espo\\Core\\Api\\ControllerActionProcessor::process", "EspoCRM API (/api/v1)"},
      // Route::run -> runController -> ControllerDispatcher::dispatch -> Controller::callAction -> the
      // action; closure routes through CallableDispatcher.
      {"Illuminate\\Routing\\Route::run", "Laravel"},
      // $response = $controller(...$arguments): Symfony, and Drupal on it.
      {"Symfony\\Component\\HttpKernel\\HttpKernel::handleRaw", "Symfony (and Drupal)"},
      {"Slim\\Handlers\\Strategies\\RequestResponse::__invoke", "Slim 4"},
      {"CodeIgniter\\CodeIgniter::runController", "CodeIgniter 4 (controllers)"},
      {"CodeIgniter\\CodeIgniter::startController", "CodeIgniter 4 (closure routes)"},
  };
  return d;
}

}  // namespace

int php_dispatcher_at(const std::vector<std::string>& names, const std::vector<std::string>& extra) {
  for (std::size_t i = 1; i < names.size(); ++i)
    if (php_dispatchers().count(names[i]) || std::find(extra.begin(), extra.end(), names[i]) != extra.end()) return static_cast<int>(i);
  return -1;
}

MadeByResult made_by(std::istream& events, const MadeByOptions& o) {
  if (o.root.empty()) throw IrError("made-by: --root is required");
  const std::string root = real(o.root);
  std::string base = root;  // a package's root: the import name starts above it
  while (fs::exists(fs::path(base) / "__init__.py") && fs::path(base).parent_path() != fs::path(base))
    base = fs::path(base).parent_path().string();

  // ------------------------------------------------------------------------------------ the events
  std::vector<Write> writes;
  std::map<std::pair<uint64_t, uint64_t>, std::string> peers;        // (pid, fd) -> address:port
  std::map<std::pair<uint64_t, uint64_t>, Stack> cstack;             // (pid, fd) -> the stack at connect
  std::map<std::pair<uint64_t, uint64_t>, uint64_t> fdhandle;        // (pid, fd) -> Node's libuv handle
  std::map<std::pair<uint64_t, uint64_t>, Stack> hstack;             // (pid, handle) -> the stack at its creation
  std::map<uint64_t, std::map<uint64_t, Stack>> ustack;              // pid -> ns -> the stack at a URL parse
  std::map<std::pair<uint64_t, uint64_t>, std::map<uint64_t, Stack>> refs;   // (pid, handle) -> ns -> stack at uv_ref
  std::map<std::pair<uint64_t, uint64_t>, std::map<uint64_t, Stack>> tasks;  // (pid, context) -> ns -> creator's stack
  std::map<std::pair<uint64_t, uint64_t>, std::map<uint64_t, Stack>> go_requests;  // (pid, *Request) -> ns -> RoundTrip's stack
  std::map<std::pair<uint64_t, uint64_t>, TlsConn> tls;              // (pid, record ns) -> its connection
  std::set<std::pair<uint64_t, uint64_t>> tls_failed;
  std::map<uint64_t, std::pair<std::string, std::string>> py_names;  // code object -> (qualified name, file)
  struct PhpName {
    std::string name, scope, file;
  };
  std::map<std::pair<uint64_t, uint64_t>, PhpName> php_names;        // (pid, frame) -> names
  std::map<std::pair<uint64_t, uint64_t>, std::pair<std::string, std::string>> native_names;  // (pid, return address) -> (function, file)
  std::map<uint64_t, uint64_t> php_build_of;                         // pid -> build

  std::string line;
  while (std::getline(events, line)) {
    if (line.find("\"made_by.") == std::string::npos) continue;
    const json d = json::parse(line, nullptr, false);
    if (d.is_discarded() || !d.is_object()) continue;
    const std::string k = d.value("kind", "");
    const uint64_t pid = d.value("pid", uint64_t{0});
    if (k == "made_by.write") {
      Write w;
      w.lang = d.value("lang", "");
      w.pid = pid, w.tid = d.value("tid", uint64_t{0}), w.ns = d.value("ns", uint64_t{0}), w.fd = d.value("fd", uint64_t{0});
      w.ctx = d.value("ctx", uint64_t{0}), w.build = d.value("build", uint64_t{0}), w.tls = d.value("tls", false);
      w.la = d["local"][0], w.lp = d["local"][1], w.ra = d["remote"][0], w.rp = d["remote"][1];
      w.stack = stack_of(d["stack"]);
      w.raw = b64decode(d.value("bytes", ""));
      if (w.lang == "php") php_build_of[pid] = w.build;
      writes.push_back(std::move(w));
    } else if (k == "made_by.connect") {
      const uint64_t fd = d.value("fd", uint64_t{0});
      peers[{pid, fd}] = inet(d["remote"][0].get<uint64_t>()) + ":" + std::to_string(d["remote"][1].get<uint64_t>());
      cstack[{pid, fd}] = stack_of(d["stack"]);  // a new connection on this descriptor: the old one's stack is gone
      if (d.value("handle", uint64_t{0})) fdhandle[{pid, fd}] = d["handle"];
    } else if (k == "made_by.stack") {
      const std::string at = d.value("at", "");
      const uint64_t ns = d.value("ns", uint64_t{0}), key = d.value("key", uint64_t{0});
      if (at == "handle") hstack[{pid, key}] = stack_of(d["stack"]);
      else if (at == "url") ustack[pid][ns] = stack_of(d["stack"]);
      else if (at == "ref") refs[{pid, key}][ns] = stack_of(d["stack"]);
      else if (at == "task") tasks[{pid, key}][ns] = stack_of(d["stack"]);
      else if (at == "go_request") go_requests[{pid, key}][ns] = stack_of(d["stack"]);
    } else if (k == "made_by.tls") {
      const uint64_t ns = d.value("ns", uint64_t{0});
      if (d.value("failed", false)) tls_failed.insert({pid, ns});
      else tls[{pid, ns}] = {d.value("fd", uint64_t{0}), d["local"][0], d["local"][1], d["remote"][0], d["remote"][1]};
    } else if (k == "made_by.name") {
      const uint64_t addr = d.value("addr", uint64_t{0});
      if (d.value("lang", "") == "py") py_names[addr] = {d.value("name", ""), d.value("file", "")};
      else if (d.value("lang", "") == "php") php_names[{pid, addr}] = {d.value("name", ""), d.value("scope", ""), d.value("file", "")};
      else if (d.value("lang", "") == "native") native_names[{pid, addr}] = {d.value("name", ""), d.value("file", "")};
    }
  }

  // -------------------------------------------------------------------------------------- naming
  auto own = [&](std::string path) -> std::string {
    if (starts(path, "file://")) path = path.substr(7);
    path = real(path);
    if (!starts(path, root + "/") || path.find("/node_modules/") != std::string::npos ||
        path.find("/site-packages/") != std::string::npos || path.find("/vendor/") != std::string::npos)
      return "";
    return path;
  };
  auto rel = [](const std::string& path, const std::string& from) { return fs::path(path).lexically_relative(from).string(); };

  auto py_node = [&](uint64_t code) -> std::string {
    const auto it = py_names.find(code);
    if (it == py_names.end()) return "";
    const std::string path = own(it->second.second);
    if (path.empty() || path.size() < 3 || path.compare(path.size() - 3, 3, ".py") != 0) return "";
    std::string mod = rel(path, base);
    mod = mod.substr(0, mod.size() - 3);
    std::replace(mod.begin(), mod.end(), '/', '.');
    if (mod.size() > 9 && mod.compare(mod.size() - 9, 9, ".__init__") == 0) mod = mod.substr(0, mod.size() - 9);
    std::string q = it->second.first;
    if (q == "<module>") return "py:" + mod;
    static const std::regex locals(R"(\.<locals>)"), tail(R"((\.)?<[^>]*>$)");
    q = std::regex_replace(std::regex_replace(q, locals, ""), tail, "");
    return "py:" + mod + (q.empty() ? "" : "." + q);
  };

  auto php_key = [](uint64_t pid, uint64_t v) { return std::make_pair(pid, v); };
  auto php_name = [&](uint64_t pid, uint64_t v) -> std::string {
    const auto it = php_names.find(php_key(pid, v));
    if (it == php_names.end()) return "";
    return (it->second.scope.empty() ? "" : it->second.scope + "::") + it->second.name;
  };
  auto php_node = [&](uint64_t pid, uint64_t v) -> std::string {
    if (o.php_build && (!php_build_of.count(pid) || php_build_of[pid] != static_cast<uint64_t>(*o.php_build))) return "";
    const auto it = php_names.find(php_key(pid, v));
    if (it == php_names.end() || it->second.file.empty()) return "";
    const std::string path = own(it->second.file);
    if (path.empty()) return "";
    if (it->second.name == "{main}") return "php:" + rel(path, root);
    return "php:" + (it->second.scope.empty() ? "" : it->second.scope + "::") + it->second.name;
  };

  // Native (Go, C, C++, Rust): as the binary frontend names a function with debug information,
  // c:<its file, relative to the root>#<its symbol>.
  auto native_node = [&](uint64_t pid, uint64_t a) -> std::string {
    const auto it = native_names.find({pid, a});
    if (it == native_names.end() || it->second.second.empty()) return "";
    const std::string path = own(it->second.second);
    return path.empty() ? "" : "c:" + rel(path, root) + "#" + it->second.first;
  };

  // JavaScript: each process's functions from V8's log, mapped to the graph by the lines enclosing them.
  std::map<std::string, std::map<uint64_t, std::string>> js_fns;  // pid -> SharedFunctionInfo -> "name file:line:col"
  if (!o.v8_logs.empty() && fs::is_directory(o.v8_logs)) {
    static const std::regex logname(R"(v8-(\d+)\.log)");
    for (const auto& entry : fs::directory_iterator(o.v8_logs)) {
      std::smatch m;
      const std::string name = entry.path().filename().string();
      if (!std::regex_match(name, m, logname)) continue;
      auto& fns = js_fns[m[1]];
      std::ifstream f(entry.path());
      std::string l;
      while (std::getline(f, l)) {
        std::vector<std::string> p;
        if (starts(l, "sfi-move,") || starts(l, "code-creation,")) {
          std::stringstream ss(l);
          std::string x;
          while (std::getline(ss, x, ',')) p.push_back(x);
        }
        try {
          // The garbage collector moves functions; the old address is kept too (a stack recorded
          // before the move holds it).
          if (starts(l, "sfi-move,") && p.size() >= 3) {
            const uint64_t from = std::stoull(p[1], nullptr, 16), to = std::stoull(p[2], nullptr, 16);
            if (fns.count(from)) fns[to] = fns[from];
          } else if (starts(l, "code-creation,") && p.size() >= 9) {
            std::string t = p[6];
            t.erase(0, t.find_first_not_of(" \t"));
            t.erase(t.find_last_not_of(" \t\r") + 1);
            fns[std::stoull(p[7], nullptr, 16)] = t;
          }
        } catch (const std::exception&) {
        }
      }
    }
  }
  struct Span {
    int64_t start, end;
    std::string id;
  };
  std::map<std::string, std::vector<Span>> spans;
  std::vector<std::tuple<std::string, std::string, std::string>> graph_edges;
  if (!o.graph.empty()) {
    std::ifstream f(o.graph);
    const json g = json::parse(f, nullptr, false);
    if (g.is_discarded()) throw IrError("made-by: " + o.graph + " is not a graph JSON file");
    for (const auto& n : g.value("nodes", json::array())) {
      const std::string kind = n.value("kind", "");
      if (n.value("frontend", "") == "js" && n.contains("loc") && (kind == "function" || kind == "module"))
        spans[n["loc"].value("file", "")].push_back({n["loc"].value("line", int64_t{1}), n["loc"].value("end_line", int64_t{1000000000}), n.value("id", "")});
    }
    for (const auto& e : g.value("edges", json::array())) graph_edges.emplace_back(e.value("from", ""), e.value("to", ""), e.value("kind", ""));
  }
  auto js_text = [&](uint64_t pid, uint64_t sfi) -> std::string {
    const auto p = js_fns.find(std::to_string(pid));
    if (p == js_fns.end()) return "";
    const auto it = p->second.find(sfi & 1 ? sfi - 1 : sfi);
    return it == p->second.end() ? "" : it->second;
  };
  auto js_text_node = [&](const std::string& text) -> std::string {  // "name file:line:col" -> the graph's id
    static const std::regex site(R"(^(.*?)\s*(\S+):(\d+):(\d+)$)");
    std::smatch m;
    if (!std::regex_match(text, m, site)) return "";
    const std::string path = own(m[2]);
    if (path.empty()) return "";
    const std::string r = rel(path, root);
    const int64_t ln = std::stoll(m[3]);
    const Span* best = nullptr;
    for (const auto& s : spans[r])
      if (s.start <= ln && ln <= s.end && (!best || s.start >= best->start)) best = &s;
    return best ? best->id : "";
  };
  auto js_node = [&](uint64_t pid, uint64_t sfi) { return js_text_node(js_text(pid, sfi)); };

  // n8n: each n8n process's steps, and the static graph's edges from each step.
  std::map<uint64_t, std::vector<N8nStep>> n8n_windows;
  for (const auto& spec : o.n8n) {
    const auto eq = spec.find('=');
    if (eq == std::string::npos) throw IrError("made-by: --n8n takes PID=EVENTLOG");
    n8n_windows[std::stoull(spec.substr(0, eq))] = n8n_steps(spec.substr(eq + 1));
  }
  std::map<std::string, std::map<std::string, std::string>> reaches;  // step -> target -> static edge kind
  for (const auto& [f, t, k] : graph_edges)
    if (starts(f, "n8n:")) reaches[f][t] = k;
  const int64_t clock_ns = std::llround(o.clock * 1e9);

  std::map<std::string, uint64_t> stats;

  // fetch() calls: the URL parse that builds the call's Request (a frame named Request, or undici's
  // _Request, above one named fetch), with a function of the program below it, in time order per
  // process; each is used once, by the first request undici writes after it.
  std::map<uint64_t, std::vector<std::pair<uint64_t, std::string>>> fetches;
  for (const auto& [pid, by_ns] : ustack) {
    for (const auto& [ns, frames] : by_ns) {
      std::vector<std::string> names;
      for (auto fr : frames) {
        const std::string t = js_text(pid, fr);
        names.push_back(t.substr(0, t.find(' ')));
      }
      const auto f = std::find(names.begin(), names.end(), "fetch");
      if (f == names.end()) continue;
      bool request = false;
      for (auto it = names.begin(); it != f; ++it) {
        std::string n = *it;
        n.erase(0, n.find_first_not_of('_'));
        if (n == "Request") request = true;
      }
      if (!request) continue;
      std::string maker;
      for (std::size_t i = static_cast<std::size_t>(f - names.begin()) + 1; i < frames.size() && maker.empty(); ++i) maker = js_node(pid, frames[i]);
      if (!maker.empty()) fetches[pid].emplace_back(ns, maker);
    }
  }
  std::map<uint64_t, std::size_t> fetch_used;

  // Each server's name, learned from the requests whose Host header was captured, by the address and
  // port they went to; and the deployment's hosts, by port, where a port is one tool's only.
  static const std::regex host_re(R"(\r\n[Hh]ost: *([^\r\n]+)\r\n)");
  std::map<std::pair<uint64_t, uint64_t>, std::string> host_of;
  for (const auto& w : writes) {
    std::smatch h;
    if (std::regex_search(w.raw, h, host_re)) host_of[{w.ra, w.rp}] = h[1];
  }
  std::map<uint64_t, std::string> by_port;
  if (!o.deployment.empty()) {
    std::ifstream f(o.deployment);
    const json dep = json::parse(f, nullptr, false);
    std::map<std::string, std::set<std::string>> ports;
    const json systems = dep.is_discarded() ? json::object() : dep.value("systems", json::object());
    for (const auto& [_, system] : systems.items())
      if (system.is_object())
        for (const auto& h : system.value("hosts", json::array())) {
          const std::string s = h.get<std::string>();
          const auto c = s.rfind(':');
          if (c != std::string::npos) ports[s.substr(c + 1)].insert(s);
        }
    for (const auto& [p, hs] : ports)
      if (hs.size() == 1) try {
          by_port[std::stoull(p)] = *hs.begin();
        } catch (const std::exception&) {
        }
  }

  // PHP: each request's handler, from any of its writes' stacks, by process and request number.
  std::map<std::pair<uint64_t, uint64_t>, std::string> php_handlers;
  for (const auto& w : writes) {
    if (w.lang != "php") continue;
    std::vector<std::string> names;
    for (auto fr : w.stack) names.push_back(php_name(w.pid, fr));
    // The first of the program's own frames below the router's dispatch frame (nearest it first): a
    // framework's own frames in between (Laravel's Controller::callAction) are passed over.
    const int at = php_dispatcher_at(names, o.php_dispatchers);
    for (int k = at - 1; k >= 0; --k) {
      const std::string node = php_node(w.pid, w.stack[static_cast<std::size_t>(k)]);
      if (!node.empty()) {
        php_handlers[{w.pid, w.ctx}] = node;
        break;
      }
    }
  }

  // The Node preload's markers: by process and thread, in time order, the socket's local port and
  // the caller.
  std::map<std::pair<uint64_t, uint64_t>, std::vector<std::tuple<uint64_t, uint64_t, std::string>>> markers;
  for (const auto& w : writes) {
    if (!starts(w.raw, "OPTUM-MADEBY1 ")) continue;
    const std::string l = w.raw.substr(0, w.raw.find('\n'));
    const auto a = l.find(' '), b = l.find(' ', a + 1);
    if (b == std::string::npos) continue;
    try {
      markers[{w.pid, w.tid}].emplace_back(w.ns, std::stoull(l.substr(a + 1, b - a - 1)), l.substr(b + 1));
    } catch (const std::exception&) {
    }
  }

  // ---------------------------------------------------------------------------------- the records
  static const std::regex http_re(R"(^(GET|POST|PUT|PATCH|DELETE|HEAD|OPTIONS) (/\S*))");
  static const std::regex table_re(R"(\b(?:into|update|from|join)\s+([A-Za-z_][\w.]*))", std::regex::icase);
  static const std::regex id_seg(R"(^(\d+|[0-9a-f]{8}-[0-9a-f-]{27,})$)", std::regex::icase);
  static const std::regex reads_my(R"(^\s*(select|with|show)\b)", std::regex::icase), reads_pg(R"(^\s*(select|with)\b)", std::regex::icase);
  static const std::regex schema(R"(^(public|dbo|main)\.)", std::regex::icase);

  std::map<std::tuple<std::string, std::string, std::string>, uint64_t> edges;
  std::map<std::string, uint64_t> unattributed;
  using Conn = std::tuple<uint64_t, uint64_t, uint64_t, uint64_t>;
  std::map<Conn, std::vector<std::pair<uint64_t, std::string>>> requests_on, responses_on;
  std::map<std::string, std::tuple<uint64_t, uint64_t, std::string>> named_line;  // request line -> (ns, pid, host)
  std::string sql_kind;

  for (const auto& w : writes) {
    if (starts(w.raw, "OPTUM-MADEBY1 ")) continue;
    if (tls_failed.count({w.pid, w.ns})) {  // an SSL_write that wrote nothing (the handshake was not done)
      ++stats["tls_retries_dropped"];
      continue;
    }
    uint64_t fd = w.fd, la = w.la, lp = w.lp, ra = w.ra, rp = w.rp;
    if (const auto t = tls.find({w.pid, w.ns}); t != tls.end()) fd = t->second.fd, la = t->second.la, lp = t->second.lp, ra = t->second.ra, rp = t->second.rp;
    const Conn conn{la, lp, ra, rp};
    const std::string& raw = w.raw;
    std::smatch m;
    const bool response = starts(raw, "HTTP/1.");
    std::string target;
    if (response) {
    } else if (std::regex_search(raw, m, http_re)) {
      std::string path = m[2].str();
      path = path.substr(0, path.find('?'));
      const std::string req_line = raw.substr(0, raw.find("\r\n"));
      std::string host;
      std::smatch h;
      if (std::regex_search(raw, h, host_re)) host = h[1];
      else if (host_of.count({ra, rp})) host = host_of[{ra, rp}];
      else if (by_port.count(rp)) host = by_port[rp];
      if (!host.empty()) {
        named_line[req_line] = {w.ns, w.pid, host};
      } else if (named_line.count(req_line) && std::get<1>(named_line[req_line]) != w.pid && w.ns - std::get<0>(named_line[req_line]) < 1000000000ULL) {
        // Not named by its own bytes (a long query string pushed the Host header past those captured):
        // the same request line written by another process just before, which a proxy is forwarding.
        host = std::get<2>(named_line[req_line]);
        ++stats["named_by_the_request_it_forwards"];
      } else {
        host = ra ? inet(ra) + ":" + std::to_string(rp) : peers.count({w.pid, fd}) ? peers[{w.pid, fd}] : "unknown";
      }
      std::string joined;
      std::stringstream ss(path);
      std::string seg;
      bool first = true;
      while (std::getline(ss, seg, '/')) {
        joined += (first ? "" : "/") + (std::regex_match(seg, id_seg) ? std::string("{}") : seg);
        first = false;
      }
      if (!path.empty() && path.back() == '/') joined += "/";
      while (!joined.empty() && joined.back() == '/') joined.pop_back();
      target = "http:" + lower(host) + joined;
    } else if (rp == 3306 && raw.size() > 5 && raw[3] == 0 && (raw[4] == 3 || raw[4] == 22)) {
      // MySQL: COM_QUERY or COM_STMT_PREPARE, cut at the packet's own length (mysqlnd reuses its buffer).
      const auto u = [&](std::size_t i) { return static_cast<std::size_t>(static_cast<unsigned char>(raw[i])); };
      const std::size_t n = u(0) | u(1) << 8 | u(2) << 16;
      const std::string text = raw.substr(5, n >= 1 ? n - 1 : 0);
      std::string bare = text;
      bare.erase(std::remove(bare.begin(), bare.end(), '`'), bare.end());
      std::smatch t;
      if (!std::regex_search(bare, t, table_re)) {
        ++stats["sql_without_a_table"];
        continue;
      }
      std::string tbl = t[1];
      target = "sql:" + tbl.substr(tbl.rfind('.') == std::string::npos ? 0 : tbl.rfind('.') + 1);
      sql_kind = std::regex_search(text, reads_my) ? "reads" : "writes";
    } else if (!raw.empty() && (raw[0] == 'Q' || raw[0] == 'P')) {
      std::size_t n = 0;
      if (raw.size() >= 5)
        for (int i = 1; i <= 4; ++i) n = n << 8 | static_cast<unsigned char>(raw[i]);
      std::string text;
      if (raw[0] == 'P') {
        const std::string body = raw.size() > 5 ? raw.substr(5, n >= 4 ? n - 4 : 0) : "";
        std::vector<std::string> parts;
        std::size_t s = 0, z;
        while ((z = body.find('\0', s)) != std::string::npos) parts.push_back(body.substr(s, z - s)), s = z + 1;
        parts.push_back(body.substr(s));
        // Parse: the statement's name, then the query (each ending in a zero byte), then binary
        // parameter types: the query is the second field, even when the capture cuts it short.
        text = parts.size() >= 2 ? parts[1] : "";
      } else {
        text = raw.size() > 5 ? raw.substr(5, n >= 5 ? n - 5 : 0) : "";
      }
      std::smatch t;
      if (!std::regex_search(text, t, table_re)) {
        ++stats["sql_without_a_table"];  // BEGIN, COMMIT, SET...
        continue;
      }
      target = "sql:" + std::regex_replace(t[1].str(), schema, "");
      sql_kind = std::regex_search(text, reads_pg) ? "reads" : "writes";
    } else {
      continue;
    }

    // Who made it: the nearest frame that is the program's own.
    auto first_own = [&](const Stack& frames) -> std::string {
      for (auto fr : frames) {
        if (w.lang == "py" && py_names.count(fr) && py_names[fr].first == "Handle._run") break;  // asyncio's loop
        const std::string n = w.lang == "py"       ? py_node(fr)
                              : w.lang == "php"    ? php_node(w.pid, fr)
                              : w.lang == "native" ? native_node(w.pid, fr)
                                                   : js_node(w.pid, fr);
        if (!n.empty()) return n;
      }
      return "";
    };
    std::string maker = first_own(w.stack);
    if (w.lang == "php" && php_handlers.count({w.pid, w.ctx})) {
      maker = php_handlers[{w.pid, w.ctx}];  // the request's handler, not the database layer nearest the write
      ++stats["php_by_the_routed_handler"];
    }
    if (response) {
      responses_on[{ra, rp, la, lp}].emplace_back(w.ns, maker);  // keyed by the client's view
      ++stats["responses"];
      continue;
    }
    ++stats["requests"];
    if (!maker.empty()) {
      ++stats["by_the_writing_stack"];
    } else if (w.lang == "py") {
      // asyncio: the function that asked for the task running at the write (the latest creation of its context).
      if (const auto t = tasks.find({w.pid, w.ctx}); t != tasks.end()) {
        auto it = t->second.upper_bound(w.ns);
        if (it != t->second.begin()) {
          maker = first_own(std::prev(it)->second);
          if (!maker.empty()) ++stats["by_the_task_creating_stack"];
        }
      }
    }
    if (maker.empty() && w.lang == "native" && w.ctx) {
      // Go's net/http: the request's caller, from the stack at its RoundTrip (the latest for this
      // *Request before the write: a request's memory can be reused).
      if (const auto g = go_requests.find({w.pid, w.ctx}); g != go_requests.end()) {
        auto it = g->second.upper_bound(w.ns);
        if (it != g->second.begin()) {
          maker = first_own(std::prev(it)->second);
          if (!maker.empty()) ++stats["by_the_go_round_trip"];
        }
      }
    }
    std::string edge_kind;
    if (maker.empty() && w.lang == "js" && markers.count({w.pid, w.tid})) {
      // The Node preload: the caller its marker named, the latest on this thread before the write, for this socket.
      const auto& ms = markers[{w.pid, w.tid}];
      for (auto it = ms.rbegin(); it != ms.rend(); ++it)
        if (std::get<0>(*it) <= w.ns && std::get<1>(*it) == lp) {
          maker = js_text_node(std::get<2>(*it));
          if (!maker.empty()) ++stats["by_the_preload"];
          break;
        }
    }
    if (maker.empty() && n8n_windows.count(w.pid) && starts(target, "http:")) {
      // n8n: the flow step running when it was written; where two overlap, the one whose static edge
      // reaches the endpoint.
      const int64_t t = static_cast<int64_t>(w.ns) + clock_ns;
      std::vector<std::string> running;
      for (const auto& s : n8n_windows[w.pid])
        if (s.start <= t && t <= s.end) running.push_back(s.id);
      if (running.size() > 1) {
        std::vector<std::string> r;
        for (const auto& s : running)
          if (reaches[s].count(target)) r.push_back(s);
        if (!r.empty()) running = r;
      }
      const std::set<std::string> distinct(running.begin(), running.end());
      if (distinct.size() == 1) {
        maker = running[0];
        edge_kind = reaches[maker].count(target) ? reaches[maker][target] : "sends_to";
        ++stats["n8n_by_the_running_step"];
      } else {
        ++stats[running.empty() ? "n8n_no_step" : "n8n_ambiguous"];
      }
    }
    if (maker.empty() && w.lang == "js") {
      bool undici = false;
      for (auto fr : w.stack) undici = undici || js_text(w.pid, fr).find("undici") != std::string::npos;
      auto& q = fetches[w.pid];
      if (undici && fetch_used[w.pid] < q.size() && q[fetch_used[w.pid]].first <= w.ns) {
        maker = q[fetch_used[w.pid]++].second;  // written by undici: the next fetch call not yet matched
        ++stats["by_the_fetch_calling_stack"];
      }
    }
    if (maker.empty()) {
      // Written later (Node's event loop). A socket from the keep-alive pool: the stack at its uv_ref just before.
      const uint64_t h = fdhandle.count({w.pid, fd}) ? fdhandle[{w.pid, fd}] : 0;
      if (const auto r = refs.find({w.pid, h}); h && r != refs.end()) {
        auto it = r->second.upper_bound(w.ns);
        if (it != r->second.begin()) {
          maker = first_own(std::prev(it)->second);
          if (!maker.empty()) ++stats["by_the_reusing_stack"];
        }
      }
      if (maker.empty() && cstack.count({w.pid, fd})) {  // who opened the connection
        maker = first_own(cstack[{w.pid, fd}]);
        if (!maker.empty()) ++stats["by_the_connecting_stack"];
      }
      if (maker.empty() && h && hstack.count({w.pid, h})) {
        maker = first_own(hstack[{w.pid, h}]);
        if (!maker.empty()) ++stats["by_the_socket_creating_stack"];
      }
    }
    // Every request is joined to its response, made by a function of the program or not: a proxy's
    // forwarded request still names the endpoint its handler answers.
    if (starts(target, "http:")) requests_on[conn].emplace_back(w.ns, target);
    if (maker.empty()) {
      ++unattributed[target];
      ++stats["made_by_no_function_of_the_program"];
      continue;
    }
    ++edges[{maker, target, !edge_kind.empty() ? edge_kind : starts(target, "sql:") ? sql_kind : "sends_to"}];
  }
  // Each HTTP request joined to the response on the same connection, in order: the endpoint triggers
  // the function that answered.
  for (auto& [conn, reqs] : requests_on) {
    auto resps = responses_on[conn];
    std::sort(reqs.begin(), reqs.end());
    std::sort(resps.begin(), resps.end());
    for (std::size_t i = 0; i < reqs.size() && i < resps.size(); ++i) {
      if (!resps[i].second.empty()) {
        ++edges[{reqs[i].second, resps[i].second, "triggers"}];
        ++stats["requests_joined_to_their_handler"];
      } else {
        ++stats["responses_by_no_function_of_the_program"];
      }
    }
  }

  MadeByResult r;
  json je = json::array(), ju = json::array();
  for (const auto& [e, n] : edges) je.push_back({{"from", std::get<0>(e)}, {"to", std::get<1>(e)}, {"kind", std::get<2>(e)}, {"count", n}});
  for (const auto& [t, n] : unattributed) ju.push_back({{"to", t}, {"count", n}});
  r.report = {{"observed_by", "eBPF (optum-observe --made-by): the function running when each request (or response) was written"},
              {"stats", stats}, {"edges", je}, {"unattributed", ju}};
  // As an Optum graph: functions, http: endpoints (external), sql: tables (stores), n8n: steps.
  std::set<std::string> ids;
  for (const auto& [e, n] : edges) ids.insert(std::get<0>(e)), ids.insert(std::get<1>(e));
  json nodes = json::array(), iedges = json::array();
  for (const auto& i : ids) {
    const std::string kind = starts(i, "http:") ? "external" : starts(i, "sql:") ? "store" : starts(i, "n8n:") ? "step" : "function";
    nodes.push_back({{"id", i}, {"kind", kind}, {"name", i.substr(i.find(':') + 1)}, {"confidence", "observed"}, {"frontend", "observe"}});
  }
  for (const auto& [e, n] : edges)
    iedges.push_back({{"from", std::get<0>(e)}, {"to", std::get<1>(e)}, {"kind", std::get<2>(e)}, {"confidence", "observed"}, {"frontend", "observe"},
                      {"attrs", {{"count", n}, {"via", "observed: the function running when it was written"}}}});
  r.ir = {{"ir_version", "0.1.0"}, {"source", root}, {"nodes", nodes}, {"edges", iedges}};
  return r;
}

}  // namespace optum
