#pragma once
// Helpers shared by the built-in frontends. Internal to Core.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "optum/ir.hpp"
#include "optum/sql.hpp"

namespace optum::frontends {

// The syntax walkers recurse once per nesting level; `a + b + c + ...` with thousands of terms
// nests that deep and would overflow the stack. Below this depth nothing is looked at.
inline constexpr int kMaxWalkDepth = 1000;

// Counts the current recursion depth for as long as it lives; `too_deep()` says to stop.
class DepthGuard {
 public:
  explicit DepthGuard(int& depth) : depth_(depth) { ++depth_; }
  ~DepthGuard() { --depth_; }
  DepthGuard(const DepthGuard&) = delete;
  DepthGuard& operator=(const DepthGuard&) = delete;
  bool too_deep() const { return depth_ > kMaxWalkDepth; }

 private:
  int& depth_;
};

// Runs f(0..n-1) on `threads` workers (0 = all cores).
template <typename F>
void parallel_for(std::size_t n, unsigned threads, F&& f) {
  if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency());
  threads = static_cast<unsigned>(std::min<std::size_t>(threads, std::max<std::size_t>(n, 1)));
  std::atomic<std::size_t> next{0};
  auto worker = [&] {
    for (std::size_t i = next++; i < n; i = next++) f(i);
  };
  std::vector<std::thread> pool;
  for (unsigned t = 1; t < threads; ++t) pool.emplace_back(worker);
  worker();
  for (auto& th : pool) th.join();
}

// The file's bytes. If it can't be read, returns "" and sets *ok = false, so callers can report it
// instead of silently analysing an empty file.
inline std::string read_file(const std::filesystem::path& p, bool* ok = nullptr) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream buf;
  if (in) buf << in.rdbuf();
  if (ok) *ok = in.is_open() && !in.bad();
  return buf.str();
}

// ASCII upper-casing, for HTTP method names.
// Decodes the simple backslash escapes of a string literal (\" \' \\ \n \t \r \`), so SQL and URLs
// read as they run. Other escapes (\x41, \u00e9...) are kept as written.
inline std::string unescape(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '\\' || i + 1 == s.size()) {
      out += s[i];
      continue;
    }
    const char n = s[i + 1];
    switch (n) {
      case '"': case '\'': case '\\': case '`': out += n; break;
      case 'n': out += '\n'; break;
      case 't': out += '\t'; break;
      case 'r': out += '\r'; break;
      default: out += s[i]; out += n; break;
    }
    ++i;
  }
  return out;
}

inline std::string to_upper(std::string s) {
  for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

// The `external` node for an HTTP endpoint whose id came from http_node_id. A "{}" in the id
// (a variable part of the URL) makes it `inferred`, otherwise `exact`. Same rule in every frontend.
// A relative URL ("/api/orders/{}?x=1"), as called from a page or a client of the same app: its
// hostless endpoint id, "http:/api/orders/{}" (the same id a route declares); "" if it isn't one.
inline std::string relative_endpoint(std::string_view url) {
  if (url.empty() || url[0] != '/' || (url.size() > 1 && url[1] == '/')) return "";
  std::string path(url.substr(0, url.find_first_of("?#")));
  while (path.size() > 1 && path.back() == '/') path.pop_back();
  return "http:" + path;
}

// A route's path as an endpoint id: its parameters (Flask's <id>, <int:id>; FastAPI's {id}) become
// "{}", as the URLs calling it are templated.
inline std::string route_endpoint(std::string_view path) {
  std::string out;
  for (std::size_t i = 0; i < path.size(); ++i) {
    const char open = path[i];
    if (open == '<' || open == '{') {
      const auto close = path.find(open == '<' ? '>' : '}', i);
      if (close != std::string_view::npos) {
        out += "{}";
        i = close;
        continue;
      }
    }
    out += open;
  }
  return relative_endpoint(out);
}

inline optum::Node http_external_node(std::string node_id, std::string frontend) {
  optum::Node n;
  n.kind = optum::NodeKind::External;
  n.name = node_id.substr(5);  // without "http:"
  n.confidence =
      node_id.find("{}") == std::string::npos ? optum::Confidence::Exact : optum::Confidence::Inferred;
  n.id = std::move(node_id);
  n.frontend = std::move(frontend);
  return n;
}

// The `store` node for a SQL table whose id came from sql_store_id.
inline optum::Node sql_store_node(std::string node_id, std::string name, std::string frontend) {
  optum::Node n;
  n.id = std::move(node_id);
  n.kind = optum::NodeKind::Store;
  n.name = std::move(name);
  n.frontend = std::move(frontend);
  return n;
}

// The edge attributes for one table of a statement: the columns it names and its declared keys.
inline nlohmann::json sql_store_attrs(const optum::SqlTables& t, const std::string& table) {
  nlohmann::json attrs = nlohmann::json::object();
  for (const auto& [tbl, cols] : t.columns) {
    if (tbl == table) attrs["columns"] = cols;
  }
  for (const auto& [tbl, keys] : t.keys) {
    if (tbl == table) attrs["keys"] = keys;  // declared PRIMARY KEY / UNIQUE: identity keys
  }
  return attrs;
}

// Records the other rules that resolve this same edge as `attrs.also_via` (sorted, no duplicates,
// never the primary `via`). Nothing is written when there are none.
inline void set_also_via(nlohmann::json& attrs, std::vector<std::string> rules, const char* primary) {
  std::sort(rules.begin(), rules.end());
  rules.erase(std::unique(rules.begin(), rules.end()), rules.end());
  if (primary) std::erase(rules, std::string(primary));
  if (!rules.empty()) attrs["also_via"] = std::move(rules);
}

// Overload sets (docs/plans/plateau.md round 3): a call whose name several candidate definitions
// share is narrowed by what is known about it. `narrowed_by` lists the narrowing kinds that removed
// at least one candidate (arg_count, overload_signature, receiver_form, ...); `candidates` is the
// number left (2 or 3) when more than one. Edges are inferred, `via` is "overload_set".
constexpr std::size_t kMaxOverloadCandidates = 3;

// A receiver named after a class says which class it holds (`option.name()` -> Option,
// `this.tokenizer.x()` -> _Tokenizer, `thisComparator.m()` -> Comparator). Case-insensitive, leading
// and trailing underscores ignored; both names 4+ characters and one the other's ending.
inline bool name_hints_class(std::string_view ident, std::string_view cls) {
  auto norm = [](std::string_view v) {
    while (!v.empty() && v.front() == '_') v.remove_prefix(1);
    while (!v.empty() && v.back() == '_') v.remove_suffix(1);
    std::string out;
    for (char c : v) out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
  };
  const std::string a = norm(ident), b = norm(cls);
  if (a.size() < 4 || b.size() < 4) return false;
  return a == b || (a.size() > b.size() ? a.ends_with(b) : b.ends_with(a));
}

// An unnarrowed set (2-3 candidates, nothing told them apart) is no edge: the candidates are kept
// on the caller node as `attrs.unresolved_calls: [{name, line, candidates: [ids]}]`, so the evidence
// stays visible without counting as a call. A frontend emits it as an EdgeOut carrying
// `attrs.__unresolved` (see unresolved_edge_attrs) and UnresolvedCalls::take()s it when assembling.
constexpr std::size_t kMaxUnresolvedCalls = 20;  // per caller

inline nlohmann::json unresolved_entry(const std::string& name, std::uint32_t line, const std::vector<std::string>& ids) {
  return {{"name", name}, {"line", line}, {"candidates", ids}};
}

struct UnresolvedCalls {
  std::map<std::string, nlohmann::json> by_caller;
  void take(const std::string& caller, nlohmann::json entry) {
    auto& list = by_caller.try_emplace(caller, nlohmann::json::array()).first->second;
    if (list.size() < kMaxUnresolvedCalls) list.push_back(std::move(entry));
  }
  void apply(Graph& g) {
    for (auto& [caller, list] : by_caller) {
      const auto idx = g.find(caller);
      if (!idx) continue;
      Node n = g.node(*idx);
      n.attrs["unresolved_calls"] = std::move(list);
      g.add_node(std::move(n));
    }
  }
};

inline void set_overload_attrs(nlohmann::json& attrs, const std::vector<std::string>& narrowed_by, std::size_t candidates) {
  attrs["via"] = "overload_set";
  if (!narrowed_by.empty()) attrs["narrowed_by"] = narrowed_by;
  if (candidates > 1) attrs["candidates"] = candidates;
}

}  // namespace optum::frontends
