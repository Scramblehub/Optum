// optum check-service: the security part of a service's gate (check_service.hpp).
#include "optum/check_service.hpp"

#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <unordered_set>

#include "optum/ir.hpp"

namespace optum {
namespace {

namespace fs = std::filesystem;
using ojson = nlohmann::ordered_json;

const std::unordered_set<std::string_view>& python_stdlib() {
  static const std::unordered_set<std::string_view> names = {
#include "frontends/python/stdlib_modules.inc"
  };
  return names;
}

struct Rule {
  const char* name;
  const char* kind;  // secret, dangerous
  std::regex re;
  const char* why;
};

const std::vector<Rule>& rules(bool js) {
  static const std::vector<Rule> common = {
      {"aws-key", "secret", std::regex(R"(AKIA[0-9A-Z]{16})"), "an AWS access key"},
      {"stripe-key", "secret", std::regex(R"((sk|rk)_live_[0-9A-Za-z]{10,})"), "a live Stripe key"},
      {"github-token", "secret", std::regex(R"(gh[pousr]_[0-9A-Za-z]{30,})"), "a GitHub token"},
      {"slack-token", "secret", std::regex(R"(xox[abposr]-[0-9A-Za-z-]{10,})"), "a Slack token"},
      {"private-key", "secret", std::regex(R"(-----BEGIN [A-Z ]*PRIVATE KEY-----)"), "a private key"},
      {"literal-secret", "secret",
       std::regex(R"((password|passwd|secret|api_?key|token)["']?\s*[:=]\s*["'][^"'\s]{8,}["'])", std::regex::icase),
       "a password or token written in the code: read it from the environment"},
  };
  static const std::vector<Rule> py = [] {
    std::vector<Rule> r = common;
    r.push_back({"eval", "dangerous", std::regex(R"((^|[^\w.])(eval|exec)\s*\()"), "eval/exec runs text as code"});
    r.push_back({"shell", "dangerous", std::regex(R"(shell\s*=\s*True|os\.system\s*\(|os\.popen\s*\()"), "a shell: one interpolated value runs a command"});
    r.push_back({"deserialise", "dangerous", std::regex(R"(pickle\.loads?\s*\(|marshal\.loads?\s*\(|yaml\.load\s*\((?![^)]*Loader\s*=\s*yaml\.SafeLoader))"),
                 "unsafe deserialisation: data becomes code"});
    r.push_back({"tls-off", "dangerous", std::regex(R"(verify\s*=\s*False|CERT_NONE|_create_unverified_context)"), "TLS verification switched off"});
    r.push_back({"sql-string", "dangerous", std::regex(R"(\.execute\s*\(\s*(f["']|["'][^"']*["']\s*(%|\+|\.format)))"),
                 "SQL built from strings: pass values as parameters"});
    return r;
  }();
  static const std::vector<Rule> jsr = [] {
    std::vector<Rule> r = common;
    r.push_back({"eval", "dangerous", std::regex(R"((^|[^\w.])eval\s*\(|new\s+Function\s*\()"), "eval runs text as code"});
    r.push_back({"shell", "dangerous", std::regex(R"(child_process|\bexecSync\s*\(|\bexec\s*\(\s*`)"), "a shell: one interpolated value runs a command"});
    r.push_back({"tls-off", "dangerous", std::regex(R"(rejectUnauthorized\s*:\s*false|NODE_TLS_REJECT_UNAUTHORIZED)"), "TLS verification switched off"});
    r.push_back({"sql-string", "dangerous", std::regex(R"(\.query\s*\(\s*(`[^`]*\$\{|["'][^"']*["']\s*\+))"), "SQL built from strings: pass values as parameters"});
    return r;
  }();
  return js ? jsr : py;
}

// Modules a generated service may use beyond the standard library: the function store's clients
// (requests; pg) and the platform.
const std::set<std::string>& store_modules() {
  static const std::set<std::string> m = {"requests", "psycopg", "optum_platform", "pg"};
  return m;
}

// Node's own modules, which can be required without "node:" (require("http")).
const std::set<std::string>& node_builtins() {
  static const std::set<std::string> m = {"assert", "async_hooks", "buffer", "child_process", "cluster", "console", "constants", "crypto", "dgram",
                                          "diagnostics_channel", "dns", "domain", "events", "fs", "fs/promises", "http", "http2", "https", "inspector",
                                          "module", "net", "os", "path", "perf_hooks", "process", "punycode", "querystring", "readline", "repl", "stream",
                                          "stream/promises", "string_decoder", "timers", "tls", "trace_events", "tty", "url", "util", "v8", "vm",
                                          "wasi", "worker_threads", "zlib"};
  return m;
}

std::string mask(const std::string& line, const std::regex& re) {
  return std::regex_replace(line, re, "[masked]");
}

}  // namespace

ojson check_service(const CheckServiceInputs& in) {
  if (!fs::is_directory(in.dir)) throw IrError(in.dir.string() + ": not a folder");
  std::set<std::string> allowed(in.allowed_modules.begin(), in.allowed_modules.end());
  ojson findings = ojson::array();
  ojson files = ojson::array();
  std::vector<fs::path> paths;
  for (const auto& e : fs::recursive_directory_iterator(in.dir)) {
    if (!e.is_regular_file()) continue;
    const std::string ext = e.path().extension().string();
    if (ext == ".py" || ext == ".js" || ext == ".mjs" || ext == ".cjs") paths.push_back(e.path());
  }
  std::sort(paths.begin(), paths.end());
  // The service's own modules: its files and packages (import common, from .db import x).
  std::set<std::string> own;
  for (const auto& p : paths) own.insert(p.stem().string());
  for (const auto& e : fs::directory_iterator(in.dir))
    if (e.is_directory()) own.insert(e.path().filename().string());
  static const std::regex py_import(R"(^\s*(?:from\s+([\w.]+)\s+import|import\s+([\w.]+(?:\s*,\s*[\w.]+)*)))");
  static const std::regex js_require(R"(require\(\s*["']([^"']+)["']\s*\)|from\s+["']([^"']+)["'])");
  for (const auto& p : paths) {
    const bool js = p.extension() != ".py";
    const std::string rel = fs::relative(p, in.dir).string();
    files.push_back(rel);
    std::ifstream f(p);
    std::string line;
    std::uint32_t n = 0;
    while (std::getline(f, line)) {
      ++n;
      const auto first = line.find_first_not_of(" \t");
      if (first == std::string::npos) continue;
      if ((!js && line[first] == '#') || (js && line.compare(first, 2, "//") == 0)) continue;  // a comment
      for (const auto& r : rules(js)) {
        if (!std::regex_search(line, r.re)) continue;
        std::string text = std::string(r.kind) == "secret" ? mask(line, r.re) : line;
        if (text.size() > 160) text = text.substr(0, 157) + "...";
        findings.push_back({{"file", rel}, {"line", n}, {"rule", r.name}, {"kind", r.kind}, {"why", r.why}, {"text", text}});
      }
      // Dependencies: imports from outside the standard library and the store's.
      std::smatch m;
      if (!js && std::regex_search(line, m, py_import)) {
        std::string mods = m[1].matched ? m[1].str() : m[2].str();
        std::stringstream ss(mods);
        for (std::string mod; std::getline(ss, mod, ',');) {
          mod.erase(0, mod.find_first_not_of(" "));
          mod = mod.substr(0, mod.find_first_of(" ."));
          if (mod.empty() || python_stdlib().count(mod) || store_modules().count(mod) || allowed.count(mod) || own.count(mod)) continue;
          findings.push_back({{"file", rel}, {"line", n}, {"rule", "dependency"}, {"kind", "dependency"},
                              {"why", "a module from outside the standard library and the store: review it (supply chain), or allow it"}, {"text", mod}});
        }
      }
      if (js)
        for (auto it = std::sregex_iterator(line.begin(), line.end(), js_require); it != std::sregex_iterator(); ++it) {
          std::string mod = (*it)[1].matched ? (*it)[1].str() : (*it)[2].str();
          if (mod.rfind("node:", 0) == 0 || mod.rfind(".", 0) == 0 || mod.rfind("/", 0) == 0) continue;  // built in, or the service's own
          if (store_modules().count(mod) || allowed.count(mod) || node_builtins().count(mod)) continue;
          findings.push_back({{"file", rel}, {"line", n}, {"rule", "dependency"}, {"kind", "dependency"},
                              {"why", "a package from outside Node's own modules and the store: review it (supply chain), or allow it"}, {"text", mod}});
        }
    }
  }
  ojson out = ojson::object();
  out["dir"] = in.dir.string();
  out["files"] = files;
  out["findings"] = findings;
  out["passed"] = findings.empty();
  out["not_checked"] = {"known vulnerabilities in the dependencies (offline: no advisory database consulted)",
                        "flaws that need data flow to see (a value reaching SQL through several names)"};
  return out;
}

std::string check_service_markdown(const ojson& r) {
  std::ostringstream s;
  s << "# Security check: " << r["dir"].get<std::string>() << "\n\n" << r["files"].size() << " files; "
    << (r["passed"].get<bool>() ? "**passed**: no finding." : "**failed**: " + std::to_string(r["findings"].size()) + " findings.") << "\n\n";
  for (const auto& f : r["findings"])
    s << "- `" << f["file"].get<std::string>() << ":" << f["line"].dump() << "` " << f["rule"].get<std::string>() << ": " << f["why"].get<std::string>()
      << "\n  `" << f["text"].get<std::string>() << "`\n";
  s << "\nNot checked: ";
  bool first = true;
  for (const auto& n : r["not_checked"]) s << (first ? "" : "; ") << n.get<std::string>(), first = false;
  s << ".\n";
  return s.str();
}

}  // namespace optum
