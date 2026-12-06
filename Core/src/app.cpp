// optum app: Optum Audit in the person's browser, served from this computer only (app.hpp).
#include "optum/app.hpp"
#include "optum/assistant.hpp"
#include "optum/dashboard.hpp"
#include "optum/plans.hpp"
#include "optum/window.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>

#include "optum/activity_log.hpp"
#include "optum/audit_report.hpp"
#include "optum/detect.hpp"
#include "optum/discover.hpp"
#include "optum/ir.hpp"
#include "optum/locale.hpp"
#include "optum/text.hpp"
#include "tabular.hpp"

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#endif
#include <httplib.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#ifdef _WIN32
#include <shellapi.h>
#else
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

namespace optum {

extern const std::string_view kAppHtml, kAppCss, kAppJs, kCatalogJson;

namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using ojson = nlohmann::ordered_json;

std::string today() { return time_text(std::time(nullptr), "%Y-%m-%d"); }
std::string stamp_now() { return time_text(std::time(nullptr), "%Y-%m-%d %H.%M.%S", true); }  // the person's own time

std::string random_token() {
  std::random_device rd;
  std::string out;
  static const char* hex = "0123456789abcdef";
  for (int i = 0; i < 32; ++i) {
    const unsigned v = rd();
    out += hex[v & 15];
    out += hex[(v >> 4) & 15];
  }
  return out;
}

bool same(const std::string& a, const std::string& b) {  // constant time for equal lengths
  if (a.size() != b.size()) return false;
  unsigned char d = 0;
  for (std::size_t i = 0; i < a.size(); ++i) d = static_cast<unsigned char>(d | (a[i] ^ b[i]));
  return d == 0;
}

json read_json_file(const fs::path& p, json fallback) {
  std::ifstream f(p);
  if (!f) return fallback;
  json j = json::parse(f, nullptr, false);
  return j.is_discarded() ? fallback : j;
}

void write_file(const fs::path& p, const std::string& text) {
  fs::create_directories(p.parent_path());
  const fs::path tmp = p.string() + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary);
    if (!f || !(f << text)) throw IrError(p.string() + ": cannot write");
  }
  fs::rename(tmp, p);
}

std::string safe_name(const std::string& n) {
  std::string out;
  for (char c : fs::path(n).filename().string())
    out += (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_') ? c : '_';
  if (out.empty() || out[0] == '.') out = "statement" + out;
  if (out.size() < 4 || out.compare(out.size() - 4, 4, ".csv") != 0) out += ".csv";
  return out.substr(0, 120);
}

void open_browser(const std::string& url) {
#ifdef _WIN32
  const std::wstring w(url.begin(), url.end());
  ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
  pid_t pid;
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
  posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
  std::string prog = "xdg-open";
  char* argv[] = {prog.data(), const_cast<char*>(url.c_str()), nullptr};
  if (posix_spawnp(&pid, prog.c_str(), &fa, nullptr, argv, environ) == 0) {
    std::thread([pid] { int st; waitpid(pid, &st, 0); }).detach();
  }
  posix_spawn_file_actions_destroy(&fa);
#endif
}

const char* os_name() {
#ifdef _WIN32
  return "windows";
#elif defined(__APPLE__)
  return "macos";
#else
  return "linux";
#endif
}

// An error's message as usage data may carry it: anything that looks like a path, a file or an address
// is replaced, and only plain characters kept (the telemetry Worker refuses the rest anyway).
std::string clean_message(const std::string& m) {
  std::string out, word;
  auto flush = [&] {
    // A path, a file name with a folder, or an address: never kept.
    out += word.find_first_of("/\\@") != std::string::npos ? std::string("(removed)") : word;
    word.clear();
  };
  for (char c : m) {
    if (c == ' ' || c == '\n' || c == '\t') {
      flush();
      out += ' ';
    } else {
      word += c;
    }
  }
  flush();
  std::string kept;
  for (char c : out)
    if (std::isalnum(static_cast<unsigned char>(c)) || std::string(" .,:;()'_+-").find(c) != std::string::npos) kept += c;
  return kept.substr(0, 200);
}

// A member of a JSON object, or fallback when it isn't an object or hasn't the key (a member of the wrong
// type still throws, as value() does).
template <class T>
T field(const json& j, const char* k, const T& fallback) {
  return j.is_object() ? j.value(k, fallback) : fallback;
}
std::string field(const json& j, const char* k, const char* fallback) { return field<std::string>(j, k, fallback); }

// An address from the options: "default" is the environment variable's, else the built-in one; "off" is none.
std::string configured_url(const std::string& given, const char* env_var, const char* built_in) {
  std::string url = given;
  if (url == "default") {
    const char* env = std::getenv(env_var);
    url = env ? env : built_in;
  }
  return url == "off" ? "" : url;
}

std::string origin_of(const std::string& url) {  // https://host[:port]/path -> https://host[:port]
  const auto p = url.find("://");
  if (p == std::string::npos) return "";
  return url.substr(0, url.find('/', p + 3));
}

// The person's choices and what was found, kept in the data folder.
class Store {
 public:
  Store(fs::path dir, json catalog) : dir_(std::move(dir)), catalog_(std::move(catalog)) { load(); }

  void load() {
    state_ = read_json_file(dir_ / "state.json", json::object());
    detected_ = read_json_file(dir_ / "detected.json", json::object());
  }
  void save() { write_file(dir_ / "state.json", state_.dump(1)); }

  const json& catalog() const { return catalog_; }
  json& state() { return state_; }
  json& detected() { return detected_; }
  const fs::path& dir() const { return dir_; }

  void set_detected(const json& d) {
    detected_ = d;
    write_file(dir_ / "detected.json", d.dump(1));
    state_["scanned"] = true;
    // What was marked personal stays so; the rest is asked again only if it's new.
    save();
  }

  std::string catalog_name(const std::string& n) const {
    auto low = [](std::string s) {
      for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      return s;
    };
    for (const auto& v : catalog_.value("vendors", json::array()))
      if (low(v.value("vendor", "")) == low(n)) return v["vendor"].get<std::string>();
    return "";
  }

  json vendor(const std::string& n) const {
    for (const auto& v : catalog_.value("vendors", json::array()))
      if (v.value("vendor", "") == n) return v;
    return json();
  }

  // The person's own AI's suggestions (optum-audit mcp writes them; only the person turns one into a decision).
  json proposals() const { return read_json_file(dir_ / "ai-proposals.json", json::object()); }

  std::string decision(const std::string& v) const {
    const json& d = state_.value("decisions", json::object());
    return d.contains(v) ? d[v].get<std::string>() : "";
  }

  // The tools to show: what was found, then what the person added. Each with the AI's suggestion, if any,
  // and whether its category is sensitive (money, people, security): those are always the person's call.
  json tools() const {
    json out = json::array();
    const json props = proposals();
    const json& by = state_.value("decided_by", json::object());
    static const std::set<std::string> kSensitive = {"payments", "payroll", "hr", "security", "accounting", "signatures"};
    auto finish = [&](json t) {
      const std::string v = t["vendor"].get<std::string>();
      t["sensitive"] = kSensitive.count(t["category"].get<std::string>()) > 0;
      if (props.contains(v) && props[v].is_object()) t["proposal"] = props[v];
      if (by.contains(v)) t["decided_by"] = by[v];
      return t;
    };
    std::set<std::string> seen;
    for (const auto& d : detected_.value("detected", json::array())) {
      const std::string v = d.value("vendor", "");
      seen.insert(v);
      const bool website_only = d.contains("browser") && d["browser"].value("visits", 0) == 0 && !d.contains("installed");
      out.push_back(finish({{"vendor", v}, {"category", d.value("category", "")}, {"path", d.value("path", "decide")}, {"evidence", d.value("evidence", "")},
                            {"used", d.value("used", false)}, {"website_only", website_only}, {"decision", decision(v)}, {"added", false}}));
    }
    for (const auto& a : state_.value("added", json::array())) {
      const std::string v = a.get<std::string>();
      if (seen.count(v)) continue;
      const json cv = vendor(v);
      const std::string cat = field(cv, "category", "");
      const json cats = catalog_.value("categories", json::object());
      out.push_back(finish({{"vendor", v}, {"category", cat}, {"path", cats.contains(cat) ? cats[cat].value("path", "decide") : "decide"},
                            {"evidence", ""}, {"used", true}, {"website_only", false}, {"decision", decision(v)}, {"added", true}}));
    }
    return out;
  }

  json statements() const {
    json out = json::array();
    std::error_code ec;
    if (fs::is_directory(dir_ / "statements", ec))
      for (const auto& e : fs::directory_iterator(dir_ / "statements", ec)) {
        std::size_t skipped = 0;
        const auto rows = tabular::read_rows(e.path(), &skipped);
        out.push_back({{"name", e.path().filename().string()}, {"rows", rows.size()}});
      }
    std::sort(out.begin(), out.end(), [](const json& a, const json& b) { return a["name"] < b["name"]; });
    return out;
  }

  json view() const {
    json names = json::array();
    for (const auto& v : catalog_.value("vendors", json::array())) names.push_back(v.value("vendor", ""));
    const json& t = state_.value("telemetry", json());
    // What the scan could read, so the page can say so when browser history wasn't found.
    json sources = json::array();
    for (const auto& x : detected_.value("sources", json::array()))
      sources.push_back({{"kind", x.value("kind", "")}, {"browser", x.value("browser", "")}, {"ok", !x.contains("error")}});
    return {{"scanned", state_.value("scanned", false)}, {"sources", sources}, {"tools", tools()}, {"statements", statements()}, {"catalog", names},
            {"report", state_.value("report", json())}, {"telemetry", t.is_object() ? json(t.value("consent", false)) : json()},
            {"version", version_}, {"data_dir", dir_.string()}, {"updates_possible", !updates_url_.empty()},
            {"telemetry_possible", telemetry_possible_}, {"updates", state_.value("updates", json())},
            {"update_url", !updates_url_.empty() && state_.value("updates", json()) == json(true) ? json(updates_url_) : json()},
            {"currency", currency()}, {"currency_auto", local_currency()}, {"currency_set", state_.value("currency", json())}};
  }

  // The person's currency: the one they chose in Settings, else their region's ("" when neither is known).
  std::string currency() const {
    const json& c = state_.value("currency", json());
    return c.is_string() && !c.get<std::string>().empty() ? c.get<std::string>() : local_currency();
  }

  // The app's own version, where newer ones are announced ("" when this build never looks), and whether
  // it can send usage data at all (when it can't, the page doesn't ask).
  void set_app(std::string version, std::string updates_url, bool telemetry_possible) {
    version_ = std::move(version);
    updates_url_ = std::move(updates_url);
    telemetry_possible_ = telemetry_possible;
  }

 private:
  fs::path dir_;
  json catalog_, state_, detected_;
  std::string version_, updates_url_;
  bool telemetry_possible_ = false;
};

}  // namespace

fs::path default_app_data() {
#ifdef _WIN32
  const char* a = std::getenv("APPDATA");
  return fs::path(a ? a : ".") / "Optum Audit";
#else
  const char* x = std::getenv("XDG_DATA_HOME");
  const char* h = std::getenv("HOME");
  if (x && *x) return fs::path(x) / "optum-audit";
  return fs::path(h ? h : ".") / ".local" / "share" / "optum-audit";
#endif
}

namespace {

json load_catalog(const AppOptions& opt) {
  if (opt.catalog.empty()) return json::parse(kCatalogJson);
  std::ifstream cf(opt.catalog);
  if (!cf) throw IrError(opt.catalog.string() + ": cannot open");
  return json::parse(cf);
}

json rpc_reply(const json& id, json result) { return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}; }
json rpc_fail(const json& id, int code, const std::string& m) { return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", m}}}}; }
json tool_text(const json& v, bool error) {
  return {{"content", json::array({{{"type", "text"}, {"text", v.is_string() ? v.get<std::string>() : v.dump(1)}}})}, {"isError", error}};
}

}  // namespace

// ---------------------------------------------------------------------------- AI connections
// Optum's three MCP servers, kept apart (each its own command, tools and permissions), managed in one place:
// Settings, AI connections. Solo runs the Audit's intake; the Workshop's two need a company engagement.

namespace {

// What the person allows each of the Audit intake's tools to do. Unset: allowed, as before there was a
// switch (linking it is already the person's own act). Kept in state.json; the MCP server reads it each call.
const char* const kAuditTools[] = {"list_tools", "propose_decision"};

bool ai_allowed(const json& state, const std::string& tool) {
  const json& a = state.value("ai", json::object());
  const json& audit = field(a, "audit", json::object());
  return !audit.is_object() || audit.value(tool, true);
}

// This program's own path, so a link command works without it being on the PATH (Windows rarely has it).
fs::path self_exe() {
#ifdef _WIN32
  std::wstring buf(32768, L'\0');
  const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
  buf.resize(n);
  return fs::path(buf);
#else
  std::error_code ec;
  return fs::read_symlink("/proc/self/exe", ec);
#endif
}

// The Audit intake's server command: optum-audit itself, or the optum-audit beside `optum app`.
std::vector<std::string> audit_mcp_command(const AppOptions& opt) {
  fs::path exe = self_exe();
  if (exe.empty() || exe.stem().string() != "optum-audit") {
    const fs::path sib = exe.empty() ? fs::path() : exe.parent_path() / ("optum-audit" + exe.extension().string());
    std::error_code ec;
    exe = !sib.empty() && fs::exists(sib, ec) ? sib : fs::path("optum-audit");
  }
  std::vector<std::string> cmd = {exe.string(), "mcp"};
  if (!opt.data.empty()) {
    cmd.push_back("--data");
    cmd.push_back(opt.data.string());
  }
  return cmd;
}

std::string shell_quote(const std::string& a) {
  if (!a.empty() && a.find_first_of(" \t\"'\\$`&|;<>()*?!#~%") == std::string::npos) return a;
#ifdef _WIN32
  return "\"" + a + "\"";
#else
  std::string q = "'";
  for (char c : a) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return q + "'";
#endif
}

json ai_connections(const AppOptions& opt, const fs::path& data, const json& state) {
  const std::vector<std::string> cmd = audit_mcp_command(opt);
  std::string line = "claude mcp add optum-audit --";
  for (const auto& a : cmd) line += " " + shell_quote(a);
  json args = json::array();
  for (std::size_t i = 1; i < cmd.size(); ++i) args.push_back(cmd[i]);
  const json config = {{"mcpServers", {{"optum-audit", {{"command", cmd[0]}, {"args", args}}}}}};
  json audit_tools = json::array({
      {{"name", "list_tools"}, {"what", "See the tools Optum found, as counts: visits, days, last use. Never your history or other sites."},
       {"allowed", ai_allowed(state, "list_tools")}},
      {{"name", "propose_decision"}, {"what", "Suggest include, skip or personal for a tool, with a reason. You accept it or not, in the Audit."},
       {"allowed", ai_allowed(state, "propose_decision")}}});
  bool on = false;
  for (const auto& t : audit_tools) on = on || t["allowed"].get<bool>();
  const json servers = json::array({
      {{"id", "audit"}, {"name", "Audit intake"}, {"available", true}, {"on", on}, {"where", "Optum Solo, on this computer"},
       {"what", "Helps you decide which of the tools found count as work tools."}, {"tools", audit_tools},
       {"claude_code", line}, {"config", config.dump(2)}, {"log", (data / "ai-log.jsonl").string()}},
      {{"id", "setup"}, {"name", "Workshop set-up"}, {"available", false}, {"on", false},
       {"where", "For company engagements: the Workshop's command line, on Linux. Not part of Optum Solo yet."},
       {"what", "Helps map a company's work: proposes edits to its answers file, which a person confirms."},
       {"tools", json::array({{{"name", "bridge"}, {"what", "Propose a link between two steps of a workflow."}},
                              {{"name", "join"}, {"what", "Propose joining two steps into one."}},
                              {{"name", "divide"}, {"what", "Propose dividing a step in two."}},
                              {{"name", "merge"}, {"what", "Propose merging tools that do the same job."}},
                              {{"name", "preview"}, {"what", "Show what the proposed edits would change."}}})},
       {"claude_code", "optum mcp setup --answers company-answers.json --recordings recordings/ --audit audit.jsonl --as \"Optum engineer\""},
       {"log", "the engagement's audit chain (--audit)"}},
      {{"id", "polish"}, {"name", "Workshop polish"}, {"available", false}, {"on", false},
       {"where", "For company engagements: the Workshop's command line, on Linux. Not part of Optum Solo yet."},
       {"what", "Helps finish a generated service: reads, tests and edits it on a working branch, never the main one."},
       {"tools", json::array({{{"name", "files"}, {"what", "List the service's files."}},
                              {{"name", "read"}, {"what", "Read a file. Never secrets or the access policy."}},
                              {{"name", "gate"}, {"what", "Run Optum's checks on the service."}},
                              {{"name", "test"}, {"what", "Run the service's tests."}},
                              {{"name", "write"}, {"what", "Change a file on the working branch, committed with its reason."}},
                              {{"name", "changes"}, {"what", "List the changes made so far."}}})},
       {"claude_code", "optum mcp polish --stack stack/ --branch polish/session --audit audit.jsonl --as \"Optum engineer\""},
       {"log", "the engagement's audit chain (--audit)"}},
  });
  // What the person's AI did, newest first: the Audit intake's log, kept with their data.
  std::vector<json> lines;
  std::ifstream f(data / "ai-log.jsonl");
  for (std::string l; std::getline(f, l);) {
    json e = json::parse(l, nullptr, false);
    if (!e.is_object()) continue;
    e["server"] = "audit";
    lines.push_back(std::move(e));
  }
  json activity = json::array();
  for (auto it = lines.rbegin(); it != lines.rend() && activity.size() < 50; ++it) activity.push_back(*it);
  return {{"servers", servers}, {"activity", activity}, {"calls", lines.size()}};
}

json audit_tool_schemas() {
  return json::array({
      {{"name", "list_tools"},
       {"description",
        "The business tools Optum Audit found on this computer (or the person added), each with what Optum saw as counts "
        "(visits, days, last use; never pages or other sites), its category, Optum's suggested path (build, keep, consolidate), "
        "the person's decision so far, your earlier suggestion, and whether it's sensitive (money, people, security)."},
       {"inputSchema", {{"type", "object"}, {"properties", json::object()}}}},
      {{"name", "propose_decision"},
       {"description",
        "Suggest a decision for one tool: include (a work tool, in the audit), exclude (skip it) or personal (never asked about again). "
        "It's a suggestion: the person sees it, with your reason, in Optum Audit and accepts it or not. Give a short reason in plain words."},
       {"inputSchema",
        {{"type", "object"},
         {"properties",
          {{"vendor", {{"type", "string"}, {"description", "the tool's name, as list_tools gives it"}}},
           {"decision", {{"type", "string"}, {"enum", {"include", "exclude", "personal"}}}},
           {"reason", {{"type", "string"}, {"description", "why, in a sentence the person will read"}}}}},
         {"required", {"vendor", "decision", "reason"}}}}},
  });
}

// The intake's tools the person allows, read now: switching one off in Settings takes effect at once.
json allowed_tool_schemas(const fs::path& data) {
  const json st = read_json_file(data / "state.json", json::object());
  json out = json::array();
  for (const auto& t : audit_tool_schemas())
    if (ai_allowed(st, t["name"].get<std::string>())) out.push_back(t);
  return out;
}

// One of the intake's tools, run against the person's data. Throws IrError with a reason the AI reads.
json audit_tool_call(const fs::path& data, const json& catalog, const std::string& name, const json& args) {
  if (!fs::exists(data)) throw IrError("Optum Audit has no data here yet: open the app and look for your tools first");
  Store store(data, catalog);
  if (name == "list_tools") {
    json list = store.tools();
    for (auto& t : list) t.erase("added");
    return {{"scanned", store.state().value("scanned", false)}, {"tools", list},
            {"note", store.state().value("scanned", false) ? "Suggestions wait for the person to accept them in Optum Audit."
                                                            : "Nothing scanned yet: ask the person to open Optum Audit and look for their tools."}};
  }
  const std::string v = args.value("vendor", ""), d = args.value("decision", ""), why = args.value("reason", "");
  if (d != "include" && d != "exclude" && d != "personal") throw IrError("decision is include, exclude or personal");
  if (why.empty() || why.size() > 500) throw IrError("a reason, up to 500 characters, for the person to read");
  bool known = false;
  for (const auto& t : store.tools()) known = known || t["vendor"] == v;
  if (!known) throw IrError("no tool named \"" + v + "\" here: use a name from list_tools");
  json props = store.proposals();
  props[v] = {{"decision", d}, {"reason", why}, {"at", now_utc()}};
  write_file(data / "ai-proposals.json", props.dump(1));
  return "Suggested " + d + " for " + v + ". The person sees it in Optum Audit, with your reason, and decides.";
}

// What the person's AI did, kept with their data. via: where the call came from, when not the MCP server.
void audit_tool_log(const fs::path& data, const std::string& tool, const json& args, bool failed, bool refused = false, const std::string& via = "") {
  std::ofstream f(data / "ai-log.jsonl", std::ios::app);
  json e = {{"at", now_utc()}, {"tool", tool}, {"arguments", args}, {"failed", failed}};
  if (refused) e["refused"] = true;  // switched off by the person
  if (!via.empty()) e["via"] = via;
  f << e.dump() << "\n";
}

}  // namespace

int run_audit_mcp(const AppOptions& opt, std::istream& in, std::ostream& out) {
  const json catalog = load_catalog(opt);
  const fs::path data = opt.data.empty() ? default_app_data() : opt.data;
  auto log = [&](const std::string& tool, const json& args, bool failed, bool refused = false) { audit_tool_log(data, tool, args, failed, refused); };
  auto call = [&](const std::string& name, const json& args) -> json { return audit_tool_call(data, catalog, name, args); };
  std::string line;
  while (std::getline(in, line)) {
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    const json msg = json::parse(line, nullptr, false);
    if (!msg.is_object() || !msg.contains("method")) {
      out << rpc_fail(msg.is_object() && msg.contains("id") ? msg["id"] : json(), -32600, "not a JSON-RPC 2.0 request").dump() << "\n" << std::flush;
      continue;
    }
    if (!msg.contains("id")) continue;  // notifications: nothing to answer
    const json id = msg["id"];
    const std::string method = msg.value("method", "");
    const json params = msg.contains("params") && msg["params"].is_object() ? msg["params"] : json::object();
    json reply;
    if (method == "initialize")
      reply = rpc_reply(id, {{"protocolVersion", params.value("protocolVersion", "2025-06-18")}, {"capabilities", {{"tools", json::object()}}},
                             {"serverInfo", {{"name", "optum-audit"}, {"version", opt.version}}},
                             {"instructions",
                              "Optum Audit's intake: help the person decide which of the tools found on their computer count as work tools. "
                              "You see counts, never their history. You suggest; they decide in the app."}});
    else if (method == "ping") reply = rpc_reply(id, json::object());
    else if (method == "tools/list") reply = rpc_reply(id, {{"tools", allowed_tool_schemas(data)}});
    else if (method == "tools/call") {
      const std::string name = params.value("name", "");
      const json args = params.contains("arguments") && params["arguments"].is_object() ? params["arguments"] : json::object();
      if (name != "list_tools" && name != "propose_decision") reply = rpc_fail(id, -32602, "no tool named \"" + name + "\"");
      else if (!ai_allowed(read_json_file(data / "state.json", json::object()), name)) {
        reply = rpc_reply(id, tool_text("The person has switched " + name + " off in Optum's Settings (AI connections). Ask them, if you need it.", true));
        log(name, args, true, true);
      } else {
        try {
          reply = rpc_reply(id, tool_text(call(name, args), false));
          log(name, args, false);
        } catch (const std::exception& e) {
          reply = rpc_reply(id, tool_text(std::string(e.what()), true));
          log(name, args, true);
        }
      }
    } else reply = rpc_fail(id, -32601, "no method \"" + method + "\"");
    out << reply.dump() << "\n" << std::flush;
  }
  return 0;
}

int run_app(const AppOptions& opt) {
  const json catalog = load_catalog(opt);
  const fs::path data = opt.data.empty() ? default_app_data() : opt.data;
  fs::create_directories(data);
  std::error_code ec;
  fs::permissions(data, fs::perms::owner_all, fs::perm_options::replace, ec);  // the person's alone
  Store store(data, catalog);
  std::mutex mu;
  const std::string token = random_token();

  // Beta usage data: only after the person says yes. Each event is built here, from counts and catalog
  // names; the page relays it. Nothing is queued without consent.
  const std::string telemetry_url = configured_url(opt.telemetry_url, "OPTUM_TELEMETRY_URL", "https://telemetry.optumssc.com/v1/events");
  std::vector<json> outbox;
  auto consented = [&] {
    const json& t = store.state().value("telemetry", json());
    return !telemetry_url.empty() && t.is_object() && t.value("consent", false) && t.contains("install");
  };
  auto track = [&](const std::string& event, json payload) {  // called with mu held
    if (!consented()) return;
    outbox.push_back({{"v", 1}, {"install", store.state()["telemetry"]["install"]}, {"app", opt.version}, {"os", os_name()}, {"event", event},
                      {"data", std::move(payload)}});
  };
  // New versions: the page asks the site for latest.json, only if the person said yes. Nothing about them
  // goes with it: a plain request for a public file.
  const std::string update_url = configured_url(opt.update_url, "OPTUM_UPDATE_URL", "https://optumssc.com/downloads/latest.json");
  store.set_app(opt.version, update_url, !telemetry_url.empty());
  std::string connect = telemetry_url.empty() ? "'self'" : "'self' " + origin_of(telemetry_url);
  if (!update_url.empty() && connect.find(origin_of(update_url)) == std::string::npos) connect += " " + origin_of(update_url);
  {
    std::lock_guard<std::mutex> l(mu);
    track("start", json::object());
  }

  httplib::Server svr;
  svr.set_payload_max_length(32 * 1024 * 1024);
  int port = 0;
  auto send_json = [](httplib::Response& res, const json& j, int status = 200) {
    res.status = status;
    res.set_content(j.dump(), "application/json");
  };
  svr.set_pre_routing_handler([&](const httplib::Request& req, httplib::Response& res) {
    res.set_header("Content-Security-Policy",
                   "default-src 'none'; script-src 'self'; style-src 'self'; connect-src " + connect + "; img-src 'self' blob: data:; "
                   "base-uri 'none'; form-action 'none'; frame-ancestors 'none'");
    res.set_header("X-Content-Type-Options", "nosniff");
    res.set_header("Referrer-Policy", "no-referrer");
    res.set_header("Cache-Control", "no-store");
    // Only this server, by its own address: another site's page (DNS rebinding) can't reach it.
    const std::string host = req.get_header_value("Host");
    if (host != "127.0.0.1:" + std::to_string(port) && host != "localhost:" + std::to_string(port)) {
      res.status = 403;
      res.set_content("not this server", "text/plain");
      return httplib::Server::HandlerResponse::Handled;
    }
    if (req.path.rfind("/api/", 0) == 0 && !same(req.get_header_value("X-Optum-Token"), token)) {
      send_json(res, {{"error", "open Optum's page from the address Optum printed"}}, 403);
      return httplib::Server::HandlerResponse::Handled;
    }
    return httplib::Server::HandlerResponse::Unhandled;
  });
  svr.set_exception_handler([&](const httplib::Request& req, httplib::Response& res, std::exception_ptr ep) {
    std::string what = "unexpected error";
    try {
      if (ep) std::rethrow_exception(ep);
    } catch (const std::exception& e) {
      what = e.what();
    }
    {
      std::lock_guard<std::mutex> l(mu);
      std::string where;
      for (char c : req.path.substr(req.path.rfind("/api/", 0) == 0 ? 5 : 0))
        if (std::islower(static_cast<unsigned char>(c)) || c == '_') where += c;
      track("error", {{"where", where.empty() ? "page" : where.substr(0, 40)}, {"message", clean_message(what)}});
    }
    send_json(res, {{"error", what}}, 500);
  });

  svr.Get("/", [&](const httplib::Request&, httplib::Response& res) { res.set_content(std::string(kAppHtml), "text/html; charset=utf-8"); });
  svr.Get("/app.css", [&](const httplib::Request&, httplib::Response& res) { res.set_content(std::string(kAppCss), "text/css; charset=utf-8"); });
  // The tab's icon: the orbit, drawn (no file to ship).
  svr.Get("/favicon.svg", [&](const httplib::Request&, httplib::Response& res) {
    res.set_content("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 32 32'><circle cx='16' cy='16' r='9' fill='none' stroke='#0a5bd6' "
                    "stroke-width='5'/><ellipse cx='16' cy='16' rx='15' ry='5' fill='none' stroke='#19b2ef' stroke-width='2' transform='rotate(-20 16 16)'/></svg>",
                    "image/svg+xml");
  });
  svr.Get("/app.js", [&](const httplib::Request&, httplib::Response& res) { res.set_content(std::string(kAppJs), "text/javascript; charset=utf-8"); });

  svr.Get("/api/state", [&](const httplib::Request&, httplib::Response& res) {
    std::lock_guard<std::mutex> l(mu);
    send_json(res, store.view());
  });

  svr.Post("/api/scan", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    DetectInputs di;
    di.catalog = store.catalog();
    di.browsers = field(b, "browsers", true);
    di.apps = field(b, "apps", true);
    di.history_files = opt.history_files;
    di.app_dirs = opt.app_dirs;
    di.as_of = opt.as_of;
    const auto t0 = std::chrono::steady_clock::now();
    const ojson d = detect(di);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::lock_guard<std::mutex> l(mu);
    store.set_detected(json::parse(d.dump()));
    {
      // Counts only: no names yet, before the person has said which tools are personal.
      long long used = 0, website = 0, sources = 0;
      for (const auto& x : d["detected"]) {
        used += x.value("used", false);
        website += x.contains("browser") && x["browser"].value("visits", 0) == 0 && !x.contains("installed");
      }
      for (const auto& x : d["sources"]) sources += !x.contains("error");
      track("scan", {{"browsers", di.browsers}, {"apps", di.apps}, {"found", d["detected"].size()}, {"used", used}, {"website_only", website},
                     {"sources", sources}, {"seconds", std::round(secs * 100) / 100}});
    }
    send_json(res, store.view());
  });

  svr.Post("/api/decide", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    const std::string v = field(b, "vendor", ""), d = field(b, "decision", "");
    if (v.empty() || (d != "include" && d != "exclude" && d != "personal")) return send_json(res, {{"error", "a tool and include, exclude or personal"}}, 400);
    std::lock_guard<std::mutex> l(mu);
    store.state()["decisions"][v] = d;
    // Who decided: the person, or the person accepting their AI's suggestion (never the AI alone).
    if (b.value("by", "") == "ai") store.state()["decided_by"][v] = "you, accepting your AI's suggestion";
    else if (store.state().contains("decided_by")) store.state()["decided_by"].erase(v);
    store.save();
    send_json(res, store.view());
  });

  svr.Post("/api/add", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    std::string n = field(b, "name", "");
    n.erase(0, n.find_first_not_of(" \t"));
    n.erase(n.find_last_not_of(" \t") + 1);  // npos + 1 is 0: all spaces, nothing left
    if (n.empty() || n.size() > 80) return send_json(res, {{"error", "a tool's name, up to 80 characters"}}, 400);
    std::lock_guard<std::mutex> l(mu);
    const std::string known = store.catalog_name(n);
    const std::string v = known.empty() ? n : known;
    auto& added = store.state()["added"];
    if (!added.is_array()) added = json::array();
    if (std::find(added.begin(), added.end(), json(v)) == added.end()) added.push_back(v);
    store.state()["decisions"][v] = "include";
    store.save();
    send_json(res, store.view());
  });

  // AI connections: the three servers, what each may do, how to link them, and what the person's AI did.
  svr.Get("/api/ai", [&](const httplib::Request&, httplib::Response& res) {
    std::lock_guard<std::mutex> l(mu);
    send_json(res, ai_connections(opt, store.dir(), store.state()));
  });
  svr.Post("/api/ai", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    if (!b.is_object() || b.value("server", "") != "audit" || !b.contains("allow") || !b["allow"].is_boolean())
      return send_json(res, {{"error", "server: \"audit\" (the only one in Optum Solo), allow: true or false, and optionally tool"}}, 400);
    const std::string tool = b.value("tool", "");
    bool known = tool.empty();
    for (const char* t : kAuditTools) known = known || tool == t;
    if (!known) return send_json(res, {{"error", "no tool named \"" + tool + "\""}}, 400);
    std::lock_guard<std::mutex> l(mu);
    json& a = store.state()["ai"]["audit"];
    if (!a.is_object()) a = json::object();
    for (const char* t : kAuditTools)
      if (tool.empty() || tool == t) a[t] = b["allow"].get<bool>();
    store.save();
    send_json(res, ai_connections(opt, store.dir(), store.state()));
  });

  // The Assistant: the person's own AI, limited to the intake's tools and their permissions. For Claude Code
  // the calls go through the MCP server (which logs them); for a model Optum runs, through the same code here.
  Assistant::Options ao;
  ao.data = store.dir();
  ao.mcp_command = audit_mcp_command(opt);
  if (opt.data.empty()) {  // the server must find the same data: say where, always
    ao.mcp_command.push_back("--data");
    ao.mcp_command.push_back(store.dir().string());
  }
  if (const char* c = std::getenv("OPTUM_CLAUDE")) ao.claude_program = c;  // tests: a stand-in
  ao.tools.schemas = [&] { return allowed_tool_schemas(store.dir()); };
  ao.tools.call = [&](const std::string& name, const json& args) -> std::string {
    const std::string via = "Assistant: a model you chose";
    if (name != "list_tools" && name != "propose_decision") throw IrError("no tool named \"" + name + "\"");
    if (!ai_allowed(read_json_file(store.dir() / "state.json", json::object()), name)) {
      audit_tool_log(store.dir(), name, args, true, true, via);
      throw IrError("The person has switched " + name + " off in Optum's Settings (AI connections).");
    }
    try {
      const json r = audit_tool_call(store.dir(), catalog, name, args);
      audit_tool_log(store.dir(), name, args, false, false, via);
      return r.is_string() ? r.get<std::string>() : r.dump(1);
    } catch (const std::exception&) {
      audit_tool_log(store.dir(), name, args, true, false, via);
      throw;
    }
  };
  Assistant assistant(ao);
  auto assistant_view = [&] {  // with mu held
    const json settings = store.state().value("assistant", json::object());
    return json{{"providers", assistant.providers(settings)}, {"provider", settings.value("provider", "claude-code")},
                {"conversations", assistant.conversations()}};
  };
  svr.Get("/api/assistant", [&](const httplib::Request&, httplib::Response& res) {
    std::lock_guard<std::mutex> l(mu);
    send_json(res, assistant_view());
  });
  svr.Post("/api/assistant/settings", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    if (!b.is_object()) return send_json(res, {{"error", "provider, and for a model you choose: base_url and model"}}, 400);
    std::lock_guard<std::mutex> l(mu);
    json& a = store.state()["assistant"];
    if (!a.is_object()) a = json::object();
    if (b.contains("provider")) {
      const std::string p = b["provider"].is_string() ? b["provider"].get<std::string>() : "";
      if (p != "claude-code" && p != "openai") return send_json(res, {{"error", "provider: claude-code or openai"}}, 400);
      a["provider"] = p;
    }
    if (b.contains("openai")) {
      const json o = b["openai"];
      const std::string url = field(o, "base_url", ""), model = field(o, "model", "");
      if (url.size() > 300 || model.size() > 200 || (!url.empty() && url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0))
        return send_json(res, {{"error", "base_url: an http:// or https:// address, up to 300 characters; model: its name"}}, 400);
      // The key, when one is given ("" forgets it): kept apart from the settings, never sent back.
      if (o.is_object() && o.contains("key")) {
        if (!o["key"].is_string()) return send_json(res, {{"error", "key: text"}}, 400);
        try {
          assistant.set_key(url, o["key"].get<std::string>());
        } catch (const std::exception& e) {
          return send_json(res, {{"error", e.what()}}, 400);
        }
      }
      a["openai"] = {{"base_url", url}, {"model", model}};
    }
    store.save();
    send_json(res, assistant_view());
  });
  svr.Post("/api/assistant/models", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    try {
      // The key typed in but not saved yet, else the one saved for that service.
      const std::string url = field(b, "base_url", "");
      const std::string typed = b.is_object() && b.contains("key") && b["key"].is_string() ? b["key"].get<std::string>() : "";
      send_json(res, {{"models", list_models(url, typed.empty() ? assistant.key_for(url) : typed)}});
    } catch (const std::exception& e) {
      send_json(res, {{"error", e.what()}}, 400);
    }
  });
  svr.Post("/api/assistant/send", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    if (!b.is_object()) return send_json(res, {{"error", "provider, message, and conversation to continue one"}}, 400);
    json settings;
    {
      std::lock_guard<std::mutex> l(mu);
      settings = store.state().value("assistant", json::object());
    }
    try {
      const std::string run = assistant.start(settings, b.value("provider", settings.value("provider", "claude-code")), b.value("conversation", ""),
                                              b.value("message", ""));
      send_json(res, {{"run", run}});
    } catch (const std::exception& e) {
      send_json(res, {{"error", e.what()}}, 400);
    }
  });
  svr.Get("/api/assistant/run", [&](const httplib::Request& req, httplib::Response& res) {
    const std::string id = req.has_param("id") ? req.get_param_value("id") : "";
    const std::size_t after = req.has_param("after") ? static_cast<std::size_t>(std::strtoull(req.get_param_value("after").c_str(), nullptr, 10)) : 0;
    const json r = assistant.poll(id, after);
    if (r.is_null()) return send_json(res, {{"error", "no such run"}}, 404);
    send_json(res, r);
  });
  // Saved conversations: one to show again, or delete.
  svr.Get("/api/assistant/conversation", [&](const httplib::Request& req, httplib::Response& res) {
    const json c = assistant.conversation(req.has_param("id") ? req.get_param_value("id") : "");
    if (c.is_null()) return send_json(res, {{"error", "no such conversation"}}, 404);
    send_json(res, c);
  });
  svr.Post("/api/assistant/conversation/delete", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    if (!assistant.forget(field(b, "id", ""))) return send_json(res, {{"error", "no such conversation, or it's still answering"}}, 400);
    std::lock_guard<std::mutex> l(mu);
    send_json(res, assistant_view());
  });
  svr.Post("/api/assistant/stop", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    send_json(res, {{"stopped", assistant.stop(field(b, "run", ""))}});
  });

  // The Dashboard: use from the scan, prices and verdicts from the last report, joined in dashboard(). With
  // the Plans: what could go and the steps to it, from the same rows; what's ticked off counts as saved.
  auto last_audit = [&] {  // with mu held
    const json& rep = store.state().value("report", json());
    return rep.is_object() && rep.contains("folder") ? read_json_file(fs::path(rep["folder"].get<std::string>()) / "audit.json", json()) : json();
  };
  auto dashboard_now = [&](const json& audit) {  // with mu held
    DashboardInputs di;
    di.detected = store.detected();
    di.tools = store.tools();
    di.audit = audit;
    // The weeks end at the scan (its sessions go no further), else today.
    di.as_of = !opt.as_of.empty() ? opt.as_of : di.detected.value("as_of", today());
    return dashboard(di);
  };
  auto plans_now = [&](const json& audit, const json& dash) {  // with mu held
    PlansInputs pi;
    pi.dashboard = dash;
    pi.audit = audit;
    pi.done = store.state().value("plan_done", json::object());
    pi.switches = store.detected().value("switches", json::array());
    json out = plans(pi);
    out["report_stamp"] = field(store.state().value("report", json()), "stamp", json());
    return out;
  };
  svr.Get("/api/dashboard", [&](const httplib::Request&, httplib::Response& res) {
    std::lock_guard<std::mutex> l(mu);
    const json audit = last_audit();
    json out = dashboard_now(audit);
    out["report_stamp"] = field(store.state().value("report", json()), "stamp", json());
    const json pl = plans_now(audit, out);
    if (out["money"].is_object()) out["money"]["saved_monthly"] = pl["saved_monthly"];
    out["time"] = pl["time"];
    send_json(res, out);
  });
  svr.Get("/api/plans", [&](const httplib::Request&, httplib::Response& res) {
    std::lock_guard<std::mutex> l(mu);
    const json audit = last_audit();
    send_json(res, plans_now(audit, dashboard_now(audit)));
  });
  // A step ticked off (done: true, dated today) or not. Only a step of the plans shown now.
  svr.Post("/api/plans/step", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    const std::string id = field(b, "id", "");
    if (!b.is_object() || !b.contains("done") || !b["done"].is_boolean()) return send_json(res, {{"error", "id: a step, and done: true or false"}}, 400);
    std::lock_guard<std::mutex> l(mu);
    const json audit = last_audit();
    bool known = false;
    const json now = plans_now(audit, dashboard_now(audit));  // kept: a loop over a temporary's member reads freed memory
    for (const auto& p : now["plans"])
      for (const auto& s : p["steps"]) known = known || s["id"] == id;
    if (!known) return send_json(res, {{"error", "no step \"" + id + "\" in your plans"}}, 400);
    json& d = store.state()["plan_done"];
    if (!d.is_object()) d = json::object();
    if (b["done"].get<bool>()) d[id] = opt.as_of.empty() ? today() : opt.as_of;
    else d.erase(id);
    store.save();
    send_json(res, plans_now(audit, dashboard_now(audit)));
  });

  svr.Post("/api/statement", [&](const httplib::Request& req, httplib::Response& res) {
    const std::string name = safe_name(req.has_param("name") ? req.get_param_value("name") : "statement.csv");
    std::lock_guard<std::mutex> l(mu);
    // Checked before it replaces anything: a statement that can't be read never costs the one already there.
    const fs::path incoming = store.dir() / "incoming" / name, target = store.dir() / "statements" / name;
    write_file(incoming, req.body);
    std::size_t skipped = 0;
    if (tabular::read_rows(incoming, &skipped).empty()) {
      std::error_code rm_ec;
      fs::remove(incoming, rm_ec);
      return send_json(res, {{"error", name + ": no rows Optum can read (a CSV with a date, a description and an amount)"}}, 400);
    }
    fs::create_directories(target.parent_path());
    fs::rename(incoming, target);
    send_json(res, store.view());
  });

  svr.Post("/api/statement/remove", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    const std::string name = safe_name(field(b, "name", ""));
    std::lock_guard<std::mutex> l(mu);
    std::error_code e;
    fs::remove(store.dir() / "statements" / name, e);
    send_json(res, store.view());
  });

  svr.Post("/api/report", [&](const httplib::Request&, httplib::Response& res) {
    std::lock_guard<std::mutex> l(mu);
    const json tools = store.tools();
    std::set<std::string> included, left_out;
    for (const auto& t : tools) (t["decision"] == "include" ? included : left_out).insert(t["vendor"].get<std::string>());
    if (included.empty()) return send_json(res, {{"error", "include at least one tool"}}, 400);
    // Only the tools the person included; what they added counts as theirs, used now.
    json det = {{"detected", json::array()}};
    for (const auto& d : store.detected().value("detected", json::array()))
      if (included.count(d.value("vendor", ""))) det["detected"].push_back(d);
    for (const auto& t : tools)
      if (t["added"].get<bool>() && included.count(t["vendor"].get<std::string>())) det["detected"].push_back({{"vendor", t["vendor"]}, {"added", true}});
    DiscoverInputs di;
    di.catalog = store.catalog();
    di.detected = det;
    di.as_of = opt.as_of.empty() ? today() : opt.as_of;
    di.leave_out = std::vector<std::string>(left_out.begin(), left_out.end());
    di.currency = store.currency();  // for a statement that doesn't say
    std::error_code e;
    if (fs::is_directory(store.dir() / "statements", e))
      for (const auto& f : fs::directory_iterator(store.dir() / "statements", e)) di.expenses.push_back(f.path());
    json disc = json::parse(discover(di).dump());
    // A statement holds all of a person's spending: what isn't a known tool is dropped, never reported.
    disc["unknown"] = json::array();

    const std::string stamp = stamp_now();
    const fs::path out = store.dir() / "reports" / stamp;
    json sessions = json::array();
    for (const auto& s : store.detected().value("sessions", json::array()))
      if (included.count(s.value("vendor", ""))) sessions.push_back(s);
    ActivityLogInputs li;
    li.browser_sessions = sessions;
    const ActivityLogs logs = activity_logs(li);

    AuditReportInputs ai;
    ai.discovery = disc;
    ai.logs = {{"apps", {{"file", "applications-log.csv"}, {"rows", logs.apps_rows}}}};
    const ojson rep = audit_report(ai);
    const std::string md = audit_report_markdown(rep);
    write_file(out / "report.md", md);
    write_file(out / "brief-for-your-ai.md", audit_handoff_markdown(rep));
    write_file(out / "applications-log.csv", logs.apps_csv);
    write_file(out / "audit.json", rep.dump(1));
    const json files = json::array({json{{"name", "report.md"}, {"label", "Your report"}},
                                    json{{"name", "brief-for-your-ai.md"}, {"label", "The brief for your AI"}},
                                    json{{"name", "applications-log.csv"}, {"label", "The applications log"}},
                                    json{{"name", "audit.json"}, {"label", "Everything, as data (JSON)"}}});
    // The headline figures too, for the dashboard (the report itself stays the source of truth).
    const json figures = {{"currency", json::parse(rep["currency"].dump())},
                          {"monthly_spend", json::parse(rep["summary"]["monthly_spend"].dump())},
                          {"saving_monthly", json::parse(rep["summary"]["potential_monthly_saving"].dump())},
                          {"build_saving_monthly", json::parse(rep["if_you_build"]["monthly_saving"].dump())}};
    const json report = {{"stamp", stamp}, {"folder", out.string()}, {"files", files}, {"markdown", md}, {"figures", figures}};
    store.state()["report"] = report;
    {
      // Counts, and the catalog names included. What the person typed in themselves is counted, never named.
      long long skipped = 0, personal = 0, added_known = 0, added_unknown = 0;
      json vendors = json::array();
      for (const auto& t : tools) {
        const std::string v = t["vendor"].get<std::string>(), d = t["decision"].get<std::string>();
        skipped += d == "exclude";
        personal += d == "personal";
        const bool known = !store.catalog_name(v).empty();
        if (t["added"].get<bool>()) (known ? added_known : added_unknown) += 1;
        if (d == "include" && known) vendors.push_back(v);
      }
      std::map<std::string, long long> by;
      for (const auto& x : rep["decisions"]) by[x["decision"].get<std::string>()]++;
      track("report", {{"included", included.size()}, {"skipped", skipped}, {"personal", personal}, {"added_known", added_known},
                       {"added_unknown", added_unknown}, {"statement", !di.expenses.empty()}, {"stages", rep["stages"].size()}, {"build", by["build"]},
                       {"keep", by["keep"]}, {"cancel", by["cancel"]}, {"consolidate", by["consolidate"]}, {"vendors", vendors}});
    }
    store.save();
    send_json(res, report);
  });

  svr.Get("/api/file", [&](const httplib::Request& req, httplib::Response& res) {
    std::lock_guard<std::mutex> l(mu);
    const json rep = store.state().value("report", json());
    const std::string name = req.has_param("name") ? req.get_param_value("name") : "";
    bool ok = false;
    if (rep.is_object())
      for (const auto& f : rep["files"]) ok = ok || f["name"] == name;
    if (!ok) return send_json(res, {{"error", "no such file"}}, 404);
    std::ifstream f(store.dir() / "reports" / rep["stamp"].get<std::string>() / name, std::ios::binary);
    if (!f) return send_json(res, {{"error", "the file is gone: make the audit again"}}, 404);
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string type = name.size() > 4 && name.substr(name.size() - 4) == ".csv" ? "text/csv" : name.substr(name.size() - 5) == ".json" ? "application/json" : "text/markdown";
    res.set_header("Content-Disposition", "attachment; filename=\"" + name + "\"");
    res.set_content(ss.str(), type + "; charset=utf-8");
  });

  svr.Post("/api/updates", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    if (update_url.empty()) return send_json(res, {{"error", "this build doesn't look for new versions"}}, 400);
    if (!b.is_object() || !b.contains("check") || !b["check"].is_boolean()) return send_json(res, {{"error", "check: true or false"}}, 400);
    std::lock_guard<std::mutex> l(mu);
    store.state()["updates"] = b["check"].get<bool>();
    store.save();
    send_json(res, store.view());
  });

  // The person's currency: "" goes back to their region's. Three letters (ISO 4217), as a statement writes it.
  svr.Post("/api/currency", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    const std::string c = field(b, "currency", "");
    bool ok = c.empty() || c.size() == 3;
    for (char ch : c) ok = ok && ch >= 'A' && ch <= 'Z';
    if (!b.is_object() || !ok) return send_json(res, {{"error", "currency: three capital letters (USD, GBP, EUR...), or \"\" for your region's"}}, 400);
    std::lock_guard<std::mutex> l(mu);
    if (c.empty()) store.state().erase("currency");
    else store.state()["currency"] = c;
    store.save();
    send_json(res, store.view());
  });

  // The download page, in the person's browser (never inside the app's window). A fixed address only.
  svr.Post("/api/open-download", [&](const httplib::Request&, httplib::Response& res) {
    open_browser("https://optumssc.com/#download");
    send_json(res, {{"ok", true}});
  });

  svr.Post("/api/telemetry", [&](const httplib::Request& req, httplib::Response& res) {
    const json b = json::parse(req.body, nullptr, false);
    if (telemetry_url.empty()) return send_json(res, {{"error", "usage data is switched off in this build"}}, 400);
    if (!b.is_object() || !b.contains("consent") || !b["consent"].is_boolean()) return send_json(res, {{"error", "consent: true or false"}}, 400);
    std::lock_guard<std::mutex> l(mu);
    json& t = store.state()["telemetry"];
    if (b["consent"].get<bool>()) {
      t["consent"] = true;
      if (!t.contains("install")) t["install"] = random_token().substr(0, 32);  // random: not tied to the person
      store.save();
      track("start", json::object());
    } else {
      t = {{"consent", false}};  // no id kept
      store.save();
      outbox.clear();
    }
    send_json(res, store.view());
  });

  // The events waiting to be sent, for the page to relay, and the address to send them to.
  svr.Get("/api/telemetry/outbox", [&](const httplib::Request&, httplib::Response& res) {
    std::lock_guard<std::mutex> l(mu);
    json events = json::array();
    if (consented() || !outbox.empty())
      for (auto& x : outbox) events.push_back(std::move(x));
    outbox.clear();
    send_json(res, {{"url", telemetry_url.empty() ? json() : json(telemetry_url)}, {"events", events}});
  });

  svr.Post("/api/forget", [&](const httplib::Request&, httplib::Response& res) {
    std::lock_guard<std::mutex> l(mu);
    track("forget", json::object());  // sent with the id being forgotten, then the id is gone
    std::error_code e;
    for (const auto& x : fs::directory_iterator(store.dir(), e)) fs::remove_all(x.path(), e);
    store.load();
    send_json(res, store.view());
  });

  port = opt.port == 0 ? svr.bind_to_any_port("127.0.0.1") : (svr.bind_to_port("127.0.0.1", opt.port) ? opt.port : -1);
  if (port <= 0) throw IrError("optum app: couldn't listen on 127.0.0.1" + (opt.port ? ":" + std::to_string(opt.port) : std::string()));
  const std::string url = "http://127.0.0.1:" + std::to_string(port) + "/#t=" + token;
  std::cout << "Optum Audit is running on this computer only.\nOpen: " << url << "\nYour data stays in " << data.string()
            << "\nClose its window, or press Ctrl+C here, when you're done." << std::endl;
  if (!opt.open_browser) {
    svr.listen_after_bind();
    return 0;
  }
  // Its own window where the computer can show one; closing it stops the app. Otherwise the browser.
  std::thread server([&] { svr.listen_after_bind(); });
  if (!opt.use_browser && show_window(url, "Optum Audit", 1180, 860)) {
    svr.stop();
    server.join();
    return 0;
  }
#ifdef _WIN32
  // A windowed program has no console: falling back to the browser, open one, so the person can see the
  // address and close it to stop the app. (Started from a console or a pipe, the output already goes there.)
  if (!GetStdHandle(STD_OUTPUT_HANDLE) && AllocConsole()) {
    std::FILE* f = nullptr;
    freopen_s(&f, "CONOUT$", "w", stdout);
    freopen_s(&f, "CONOUT$", "w", stderr);
    std::cout.clear();
    std::cout << "Optum Audit is running on this computer only, in your browser.\nIf it didn't open, go to: " << url
              << "\nClose this window when you're done." << std::endl;
  }
#endif
  open_browser(url);
  server.join();
  return 0;
}

}  // namespace optum
