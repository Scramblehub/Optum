// optum mcp: the Workshop's MCP servers (mcp.hpp).
#include "optum/mcp.hpp"

#include <fstream>
#include <iostream>
#include <chrono>
#include <unistd.h>
#include <set>
#include <sstream>

#include "optum/answers.hpp"
#include "optum/audit.hpp"
#include "optum/check_service.hpp"
#include "optum/gate.hpp"
#include "optum/process.hpp"
#include "optum/provenance.hpp"
#include "optum/structure.hpp"
#include "optum/infer.hpp"
#include "optum/ir.hpp"
#include "optum/version.hpp"

namespace optum {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

json rpc_error(const json& id, int code, const std::string& message) {
  return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

json text_result(const json& value, bool is_error) {
  return {{"content", json::array({{{"type", "text"}, {"text", value.is_string() ? value.get<std::string>() : value.dump(1)}}})},
          {"isError", is_error}};
}

json read_answers(const fs::path& p) {
  if (!fs::exists(p)) return {{"answers_version", "0.1"}, {"interviews", json::array()}, {"facts", json::array()}, {"workflow_edits", json::array()}};
  std::ifstream f(p);
  json a = json::parse(f, nullptr, false);
  if (a.is_discarded() || !a.is_object()) throw IrError(p.string() + ": not a JSON object");
  return a;
}

void write_answers(const fs::path& p, const json& a) {
  const fs::path tmp = p.string() + ".tmp";
  {
    std::ofstream f(tmp);
    if (!f) throw IrError(tmp.string() + ": cannot write");
    f << a.dump(2) << "\n";
  }
  fs::rename(tmp, p);  // whole or not at all
}

json workflow_schema() {
  return {{"type", "object"}, {"properties", {{"system", {{"type", "string"}}}, {"resource", {{"type", "string"}}}}}, {"required", {"system", "resource"}}};
}

json common_props() {
  return {{"source", {{"type", "string"}, {"description", "the answer it comes from: an interview's id, or \"document: <what>\""}}},
          {"marked_by", {{"type", "string"}, {"description", "the role of who asked for it (not a name)"}}},
          {"name", {{"type", "string"}, {"description", "the process's name, in the company's words"}}}};
}

}  // namespace

json mcp_handle(const McpServer& server, const json& msg) {
  if (!msg.is_object() || msg.value("jsonrpc", "") != "2.0" || !msg.contains("method") || !msg["method"].is_string())
    return rpc_error(msg.is_object() && msg.contains("id") ? msg["id"] : json(), -32600, "not a JSON-RPC 2.0 request");
  const std::string method = msg["method"].get<std::string>();
  const bool notification = !msg.contains("id");
  const json id = notification ? json() : msg["id"];
  const json params = msg.contains("params") && msg["params"].is_object() ? msg["params"] : json::object();
  if (notification) return nullptr;  // notifications/initialized, cancelled...: nothing to answer
  if (method == "initialize") {
    const std::string asked = params.value("protocolVersion", "2025-06-18");
    return {{"jsonrpc", "2.0"}, {"id", id},
            {"result", {{"protocolVersion", asked}, {"capabilities", {{"tools", json::object()}}},
                        {"serverInfo", {{"name", server.name}, {"version", std::string(version())}}}}}};
  }
  if (method == "ping") return {{"jsonrpc", "2.0"}, {"id", id}, {"result", json::object()}};
  if (method == "tools/list") {
    json tools = json::array();
    for (const auto& t : server.tools) tools.push_back({{"name", t.name}, {"description", t.description}, {"inputSchema", t.input_schema}});
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"tools", tools}}}};
  }
  if (method == "tools/call") {
    const std::string name = params.value("name", "");
    const json args = params.contains("arguments") && params["arguments"].is_object() ? params["arguments"] : json::object();
    const McpTool* tool = nullptr;
    for (const auto& t : server.tools)
      if (t.name == name) tool = &t;
    if (!tool) return rpc_error(id, -32602, "no tool named \"" + name + "\"");
    // The intent is recorded before the call runs: if it can't be, nothing runs. The outcome is recorded
    // after, under the same operation id; an intent with no outcome is an operation whose end is unknown
    // (mcp_unfinished), never one reported as not having happened.
    std::string op;
    const std::string action = "mcp " + server.name + " " + name;
    if (!server.audit_log.empty()) {
      const json intent = audit_append(server.audit_log, server.actor, action + " (started)", server.subject, {{"arguments", args}});
      op = intent["hash"].get<std::string>().substr(0, 16);
    }
    json result;
    bool failed = false;
    try {
      result = tool->call(args);
    } catch (const std::exception& e) {
      result = std::string(e.what());
      failed = true;
    }
    if (!server.audit_log.empty()) {
      try {
        audit_append(server.audit_log, server.actor, action, server.subject,
                     {{"op", op}, {"failed", failed}, {"error", failed ? result : json()}});
      } catch (const std::exception& e) {
        return rpc_error(id, -32603,
                         "operation " + op + (failed ? " failed" : " ran") + ", but its outcome couldn't be recorded (" + e.what() +
                             "): don't retry it before checking what it did");
      }
    }
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", text_result(result, failed)}};
  }
  return rpc_error(id, -32601, "no method \"" + method + "\"");
}

std::vector<json> mcp_unfinished(const std::filesystem::path& log) {
  std::vector<json> started;
  std::set<std::string> ended;
  if (!std::filesystem::exists(log)) return started;
  std::ifstream f(log);
  for (std::string line; std::getline(f, line);) {
    const json e = json::parse(line, nullptr, false);
    if (!e.is_object() || !e.contains("action") || !e["action"].is_string()) continue;
    const std::string a = e["action"].get<std::string>();
    if (a.rfind("mcp ", 0) != 0) continue;
    if (a.ends_with(" (started)")) started.push_back(e);
    else if (e.contains("detail") && e["detail"].contains("op")) ended.insert(e["detail"]["op"].get<std::string>());
  }
  std::vector<json> out;
  for (const auto& e : started) {
    const std::string op = e["hash"].get<std::string>().substr(0, 16);
    if (!ended.count(op))
      out.push_back({{"op", op}, {"at", e.value("at", "")}, {"action", e["action"]}, {"arguments", e["detail"].value("arguments", json())}});
  }
  return out;
}

void mcp_serve(const McpServer& server, std::istream& in, std::ostream& out) {
  if (!server.audit_log.empty())
    for (const auto& u : mcp_unfinished(server.audit_log))
      std::cerr << "optum mcp: operation " << u["op"].get<std::string>() << " (" << u["action"].get<std::string>() << ", "
                << u["at"].get<std::string>() << ") started with no record of how it ended: check what it did\n";
  for (std::string line; std::getline(in, line);) {
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    const json msg = json::parse(line, nullptr, false);
    json answer;
    if (msg.is_discarded()) answer = rpc_error(nullptr, -32700, "not JSON");
    else {
      try {
        answer = mcp_handle(server, msg);
      } catch (const std::exception& e) {  // the audit chain refusing, say: the call is answered, not the server lost
        answer = rpc_error(msg.is_object() && msg.contains("id") ? msg["id"] : json(), -32603, e.what());
      }
    }
    if (!answer.is_null()) out << answer.dump() << "\n" << std::flush;
  }
}

std::vector<McpTool> mcp_setup_tools(const McpSetupOptions& opt) {
  // One edit, proposed: checked with the whole file, written only if the check passes, and returned
  // with its evidence in the recordings.
  auto propose = [opt](const std::string& op, json edit) -> json {
    json a = read_answers(opt.answers);
    if (!a.contains("workflow_edits") || !a["workflow_edits"].is_array()) a["workflow_edits"] = json::array();
    std::set<std::string> ids;
    for (const char* list : {"interviews", "facts", "workflow_edits"})
      for (const auto& x : a.value(list, json::array()))
        if (x.is_object() && x.contains("id") && x["id"].is_string()) ids.insert(x["id"].get<std::string>());
    std::size_t n = a["workflow_edits"].size() + 1;
    while (ids.count("m" + std::to_string(n))) ++n;
    edit["id"] = "m" + std::to_string(n);
    edit["op"] = op;
    edit["status"] = "proposed";  // a person confirms it, in the file
    a["workflow_edits"].push_back(edit);
    const auto warnings = check_answers(a);  // throws with every problem: nothing written
    InferOptions io;
    io.recordings = opt.recordings;
    json one = a;
    one["workflow_edits"] = json::array({edit});
    const auto evidence = workflow_edit_evidence(load_recordings(io), one);
    write_answers(opt.answers, a);
    json out = json::parse(evidence[0].dump());
    out["written_to"] = opt.answers.string();
    out["next"] = "a person reviews it and sets \"status\": \"confirmed\" in the answers file; optum model --answers applies it";
    if (!warnings.empty()) out["answers_warnings"] = warnings;
    return out;
  };
  auto pick = [](const json& args, std::initializer_list<const char*> keys) {
    json e = json::object();
    for (const char* k : keys)
      if (args.contains(k)) e[k] = args[k];
    return e;
  };
  json key_schema = {{"type", "object"}, {"properties", {{"from", {{"type", "string"}}}, {"to", {{"type", "string"}}}}}, {"required", {"from", "to"}}};
  std::vector<McpTool> tools;
  {
    json props = common_props();
    props["from"] = workflow_schema();
    props["to"] = workflow_schema();
    props["key"] = key_schema;
    props["typical"] = {{"type", "string"}, {"description", "how long the step off the software typically takes, as the company says"}};
    tools.push_back({"bridge",
                     "Propose one process across two workflows with a step off the software between (fabrication between a CAD release and "
                     "a QC inspection), joined by a key. Writes a proposed edit to the answers file and returns its evidence.",
                     {{"type", "object"}, {"properties", props}, {"required", {"from", "to", "key", "source"}}},
                     [propose, pick](const json& a) { return propose("bridge", pick(a, {"from", "to", "key", "typical", "source", "marked_by", "name"})); }});
  }
  {
    json props = common_props();
    props["from"] = workflow_schema();
    props["to"] = workflow_schema();
    props["key"] = key_schema;
    tools.push_back({"join", "Propose one process across two workflows the software links by a key Optum didn't pick up. Writes a proposed edit.",
                     {{"type", "object"}, {"properties", props}, {"required", {"from", "to", "key", "source"}}},
                     [propose, pick](const json& a) { return propose("join", pick(a, {"from", "to", "key", "source", "marked_by", "name"})); }});
  }
  {
    json props = common_props();
    props["workflow"] = workflow_schema();
    props["by"] = {{"type", "object"}, {"description", "{\"field\": F} or {\"actor\": true}"}};
    props["parts"] = {{"type", "array"}, {"items", {{"type", "object"}, {"properties", {{"name", {{"type", "string"}}}, {"values", {{"type", "array"}}}}}}}};
    tools.push_back({"divide", "Propose two or more processes where the recordings show one (wholesale and web orders), told apart by a field or by who does them.",
                     {{"type", "object"}, {"properties", props}, {"required", {"workflow", "by", "parts", "source"}}},
                     [propose, pick](const json& a) { return propose("divide", pick(a, {"workflow", "by", "parts", "source", "marked_by", "name"})); }});
  }
  {
    json props = common_props();
    props["workflows"] = {{"type", "array"}, {"items", workflow_schema()}};
    tools.push_back({"merge", "Propose one process done in several places (phone orders in the CRM, web orders in the shop).",
                     {{"type", "object"}, {"properties", props}, {"required", {"workflows", "name", "source"}}},
                     [propose, pick](const json& a) { return propose("merge", pick(a, {"workflows", "name", "source", "marked_by"})); }});
  }
  tools.push_back({"preview",
                   "The bridge candidates found in the recordings, and every workflow edit in the answers file with its evidence, warnings "
                   "and status (proposed or confirmed).",
                   {{"type", "object"}, {"properties", json::object()}},
                   [opt](const json&) {
                     BridgeOptions bo;
                     bo.recordings = opt.recordings;
                     if (fs::exists(opt.answers)) bo.answers = read_answers(opt.answers);
                     return json::parse(find_bridges(bo).dump());
                   }});
  return tools;
}

namespace {

ProcessResult git(const fs::path& repo, std::vector<std::string> args, const std::string& input = "") {
  args.insert(args.begin(), {"git", "-C", repo.string()});
  return run_process(args, input, std::chrono::seconds(60));
}

std::string git_ok(const fs::path& repo, const std::vector<std::string>& args) {
  const auto r = git(repo, args);
  if (r.exit_code != 0) throw IrError("git " + args[0] + ": " + r.err);
  return r.out;
}

std::string trim(std::string s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
  return s;
}

std::string lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// A path relative to the stack, inside it ("" if it isn't).
std::string inside(const std::string& rel) {
  if (rel.empty() || fs::path(rel).is_absolute()) return "";
  const fs::path norm = fs::path(rel).lexically_normal();
  const std::string s = norm.generic_string();
  if (s.empty() || s == "." || s.rfind("..", 0) == 0) return "";
  return s;
}

// Never served or written: secrets, and recordings (values).
std::string secret_or_values(const std::string& rel) {
  const std::string l = lower(rel);
  const std::string name = lower(fs::path(rel).filename().string());
  if (l.rfind(".git/", 0) == 0 || l == ".git") return "git's own files";
  if (name.rfind(".env", 0) == 0 || name.ends_with(".pem") || name.ends_with(".key") || name.ends_with(".p12") || name == "id_rsa" ||
      l.find("secret") != std::string::npos || l.find("credential") != std::string::npos)
    return "a secret: secrets come from the environment, and the session never sees them";
  if (name.ends_with(".jsonl") && (l.find("recording") != std::string::npos || l.find("/rec/") != std::string::npos || l.rfind("rec/", 0) == 0))
    return "recordings hold values: the session sees specs, never recorded values";
  return "";
}

// Never written: the customer's security settings, and generation's inputs.
std::string not_writable(const std::string& rel) {
  if (const std::string s = secret_or_values(rel); !s.empty()) return s;
  const std::string l = lower(rel);
  const std::string name = lower(fs::path(rel).filename().string());
  for (const char* k : {"access", "policy", "permission", "security", "rbac", "iam"})
    if (l.find(k) != std::string::npos) return "the access policy and security settings are the customer's (docs/plans/access-and-permissions.md)";
  if (name == "plan.json" || name == "answers.json") return "what generation read: polish doesn't go back to the generator (a finding for a second round)";
  if (name == "polish.jsonl") return "the session's own log: written by the session, not edited";
  return "";
}

// The file a stack path names, with no link anywhere on its way (the stack itself may sit under one):
// a link inside the stack could point anywhere, so it is refused for reading and writing alike. The
// resolved path must still be under the stack's own resolved path.
fs::path no_links(const fs::path& stack, const std::string& rel) {
  fs::path at = stack;
  for (const auto& part : fs::path(rel)) {
    at /= part;
    if (fs::is_symlink(at)) throw IrError(rel + ": a link on its path: refused (a link could lead out of the stack)");
  }
  const std::string root = fs::weakly_canonical(stack).generic_string() + "/";
  const std::string real = fs::weakly_canonical(at).generic_string();
  if (real.rfind(root, 0) != 0) throw IrError(rel + ": not inside the stack");
  return at;
}

// The service folder a file belongs to: the nearest folder above it with a plan.json ("" = the stack).
fs::path service_of(const fs::path& stack, const std::string& rel) {
  for (fs::path d = fs::path(rel).parent_path(); !d.empty(); d = d.parent_path())
    if (fs::exists(stack / d / "plan.json")) return d;
  return fs::exists(stack / "plan.json") ? fs::path(".") : fs::path();
}

}  // namespace

std::vector<McpTool> mcp_polish_tools(const McpPolishOptions& opt) {
  const fs::path stack = fs::absolute(opt.stack);
  if (git(stack, {"rev-parse", "--git-dir"}).exit_code != 0) throw IrError(stack.string() + ": not a git repository");
  if (!trim(git_ok(stack, {"status", "--porcelain", "--untracked-files=no"})).empty())
    throw IrError(stack.string() + ": uncommitted changes: the session starts from a commit");
  const std::string branch = opt.branch.empty() ? "polish/session" : opt.branch;
  if (git(stack, {"check-ref-format", "--branch", branch}).exit_code != 0) throw IrError("\"" + branch + "\" isn't a branch name");
  const std::string base = trim(git_ok(stack, {"rev-parse", "HEAD"}));
  if (git(stack, {"rev-parse", "--verify", "--quiet", "refs/heads/" + branch}).exit_code == 0) git_ok(stack, {"checkout", "-q", branch});
  else git_ok(stack, {"checkout", "-q", "-b", branch});
  const std::string author = "optum mcp (" + (opt.actor.empty() ? std::string("polish session") : opt.actor) + ")";

  auto on_branch = [stack, branch]() {
    const std::string head = trim(git_ok(stack, {"rev-parse", "--abbrev-ref", "HEAD"}));
    if (head != branch) throw IrError("the stack is on \"" + head + "\", not the session's branch \"" + branch + "\": nothing written");
  };
  auto tracked = [stack]() {
    std::vector<std::string> out;
    std::istringstream ss(git_ok(stack, {"ls-files"}));
    for (std::string l; std::getline(ss, l);)
      if (secret_or_values(l).empty()) out.push_back(l);
    return out;
  };

  std::vector<McpTool> tools;
  tools.push_back({"files", "The stack's tracked files (secrets and recordings left out).", {{"type", "object"}, {"properties", json::object()}},
                   [tracked](const json&) { return json(tracked()); }});
  tools.push_back({"read", "A file of the stack, by its path in the stack.",
                   {{"type", "object"}, {"properties", {{"path", {{"type", "string"}}}}}, {"required", {"path"}}},
                   [stack](const json& a) -> json {
                     const std::string rel = inside(a.value("path", ""));
                     if (rel.empty()) throw IrError("not a path inside the stack");
                     if (const std::string why = secret_or_values(rel); !why.empty()) throw IrError(rel + ": not served: " + why);
                     std::ifstream f(no_links(stack, rel), std::ios::binary);
                     if (!f) throw IrError(rel + ": no such file");
                     std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                     if (text.size() > 256 * 1024) throw IrError(rel + ": over 256 KB");
                     return text;
                   }});
  tools.push_back({"gate", "The gate (optum gate) on each generated service in the stack, and the security check on the whole stack.",
                   {{"type", "object"}, {"properties", json::object()}},
                   [stack, stores = opt.stores](const json&) -> json {
                     CheckServiceInputs ci;
                     ci.dir = stack;
                     const auto sec = check_service(ci);
                     bool passed = sec["passed"].get<bool>();
                     json services = json::array();
                     for (const auto& e : fs::recursive_directory_iterator(stack)) {
                       if (e.path().filename() != "plan.json" || e.path().string().find("/.git/") != std::string::npos) continue;
                       const fs::path dir = e.path().parent_path();
                       if (!fs::exists(dir / "service.py") && !fs::exists(dir / "service.js")) continue;
                       GateInputs gi;
                       gi.service = dir;
                       gi.stores = stores;
                       const auto g = gate(gi);
                       passed = passed && g["passed"].get<bool>();
                       json r = json::parse(g.dump());
                       r["service"] = fs::relative(dir, stack).generic_string();
                       services.push_back(r);
                     }
                     json secj = json::parse(sec.dump());
                     secj.erase("dir");
                     return {{"passed", passed}, {"stack_security", secj}, {"services", services},
                             {"see_also", "structure: the graph at the session's start against now"}};
                   }});
  tools.push_back({"test", "The stack's own tests, run in the stack.", {{"type", "object"}, {"properties", json::object()}},
                   [stack, cmd = opt.test_command](const json&) -> json {
                     if (cmd.empty()) throw IrError("no test command was given when the session opened (--test)");
                     std::vector<std::string> argv = {"env", "-C", stack.string()};
                     for (auto& x : split_command(cmd)) argv.push_back(x);
                     const auto r = run_process(argv, "", std::chrono::minutes(10));
                     auto tail = [](const std::string& s) { return s.size() > 6000 ? "..." + s.substr(s.size() - 6000) : s; };
                     return {{"passed", r.exit_code == 0}, {"exit_code", r.exit_code}, {"timed_out", r.timed_out}, {"out", tail(r.out)}, {"err", tail(r.err)}};
                   }});
  tools.push_back({"write",
                   "Write a file on the session's working branch, committed with the reason. Refused: secrets, the access policy and "
                   "security settings, plan.json and answers.json.",
                   {{"type", "object"},
                    {"properties", {{"path", {{"type", "string"}}}, {"content", {{"type", "string"}}},
                                    {"why", {{"type", "string"}, {"description", "the reason, for the commit and the session summary"}}}}},
                    {"required", {"path", "content", "why"}}},
                   [stack, on_branch, author](const json& a) -> json {
                     const std::string rel = inside(a.value("path", ""));
                     const std::string why = a.value("why", "");
                     if (rel.empty()) throw IrError("not a path inside the stack");
                     if (why.empty()) throw IrError("a change needs its reason (\"why\")");
                     if (const std::string no = not_writable(rel); !no.empty()) throw IrError(rel + ": not written: " + no);
                     on_branch();
                     const fs::path target = no_links(stack, rel);  // no following a link out of the stack
                     fs::create_directories(target.parent_path());
                     {
                       std::ofstream f(target, std::ios::binary);
                       if (!f) throw IrError(rel + ": cannot write");
                       f << a.value("content", "");
                     }
                     std::vector<std::string> paths = {rel};
                     const fs::path svc = service_of(stack, rel);
                     if (!svc.empty()) {
                       const fs::path log = stack / svc / "polish.jsonl";
                       std::ofstream lf(log, std::ios::app);
                       lf << json({{"file", rel}, {"why", why}, {"by", author}}).dump() << "\n";
                       paths.push_back((svc / "polish.jsonl").lexically_normal().generic_string());
                     }
                     std::vector<std::string> add = {"add", "--"};
                     add.insert(add.end(), paths.begin(), paths.end());
                     git_ok(stack, add);
                     if (git(stack, {"diff", "--cached", "--quiet"}).exit_code == 0) return {{"changed", false}, {"path", rel}};
                     git_ok(stack, {"-c", "user.name=" + author, "-c", "user.email=mcp@optum.invalid", "commit", "-q", "-m", "polish: " + why});
                     return {{"changed", true}, {"path", rel}, {"commit", trim(git_ok(stack, {"rev-parse", "HEAD"}))},
                             {"next", "a person reviews and approves it; run test and gate"}};
                   }});
  if (opt.build_graph)
    tools.push_back({"structure",
                     "The structure check: the stack's graph when the session opened against the working branch now. Names and places only, "
                     "or a behaviour change (then the replay must agree before it's approved).",
                     {{"type", "object"}, {"properties", json::object()}},
                     [stack, base, build = opt.build_graph](const json&) -> json {
                       // The session's start, checked out apart (a detached worktree), never touching the stack's.
                       const fs::path tmp = fs::temp_directory_path() / ("optum-structure-" + base.substr(0, 12) + "-" + std::to_string(::getpid()));
                       fs::remove_all(tmp);
                       git_ok(stack, {"worktree", "add", "-q", "--detach", tmp.string(), base});
                       json r;
                       try {
                         const Graph before = build(tmp);
                         const Graph after = build(stack);
                         r = json::parse(structure_diff(before, after).dump());
                       } catch (...) {
                         git(stack, {"worktree", "remove", "--force", tmp.string()});
                         throw;
                       }
                       git(stack, {"worktree", "remove", "--force", tmp.string()});
                       return r;
                     }});
  tools.push_back({"changes", "The session so far: the working branch's commits and the files changed since it opened.",
                   {{"type", "object"}, {"properties", json::object()}},
                   [stack, base, branch](const json&) -> json {
                     json commits = json::array();
                     std::istringstream ss(git_ok(stack, {"log", "--format=%H%x09%s", base + ".." + branch}));
                     for (std::string l; std::getline(ss, l);) {
                       const auto tab = l.find('\t');
                       commits.push_back({{"commit", l.substr(0, tab)}, {"message", tab == std::string::npos ? "" : l.substr(tab + 1)}});
                     }
                     json files = json::array();
                     std::istringstream fs2(git_ok(stack, {"diff", "--stat", base, branch}));
                     for (std::string l; std::getline(fs2, l);) files.push_back(trim(l));
                     return {{"branch", branch}, {"from", base}, {"commits", commits}, {"diff_stat", files}};
                   }});
  // The session's end: what changed and why, with its checks, kept with the stack.
  {
    std::function<json(const json&)> changes, gate_call, structure_call;
    for (const auto& t : tools) {
      if (t.name == "changes") changes = t.call;
      if (t.name == "gate") gate_call = t.call;
      if (t.name == "structure") structure_call = t.call;
    }
    tools.push_back({"summary",
                     "End the session: write POLISH-SUMMARY.md (each change and why, the gate, the structure check, the tests) to the working "
                     "branch and commit it. People review it with the branch.",
                     {{"type", "object"}, {"properties", {{"note", {{"type", "string"}, {"description", "anything the reviewers should know"}}}}}},
                     [stack, on_branch, author, branch, changes, gate_call, structure_call, cmd = opt.test_command](const json& a) -> json {
                       on_branch();
                       const json ch = changes(json::object());
                       const json g = gate_call(json::object());
                       const json st = structure_call ? structure_call(json::object()) : json();
                       std::ostringstream md;
                       md << "# Polish session: " << branch << "\n\nBy " << author << ", from " << ch["from"].get<std::string>().substr(0, 12) << ".\n\n";
                       if (a.contains("note") && a["note"].is_string() && !a["note"].get<std::string>().empty()) md << a["note"].get<std::string>() << "\n\n";
                       md << "## Changes (" << ch["commits"].size() << ")\n\n";
                       for (auto it = ch["commits"].rbegin(); it != ch["commits"].rend(); ++it)
                         md << "- " << (*it)["message"].get<std::string>() << " (`" << (*it)["commit"].get<std::string>().substr(0, 12) << "`)\n";
                       md << "\n## Checks\n\n- gate: " << (g.value("passed", false) ? "passed" : "**failed**") << "\n";
                       if (st.is_object())
                         md << "- structure: " << st.value("verdict", "") << " (" << st.value("renamed", json::array()).size() << " renamed, "
                            << st.value("moved", json::array()).size() << " moved)\n";
                       else
                         md << "- structure: not run\n";
                       md << "- tests: " << (cmd.empty() ? std::string("no test command given") : "run with `test` (" + cmd + ")") << "\n";
                       md << "\n## Files\n\n```\n";
                       for (const auto& l : ch["diff_stat"]) md << l.get<std::string>() << "\n";
                       md << "```\n\nNothing here is approved yet: a person reviews the branch and approves each change.\n";
                       {
                         std::ofstream f(stack / "POLISH-SUMMARY.md");
                         f << md.str();
                       }
                       git_ok(stack, {"add", "--", "POLISH-SUMMARY.md"});
                       git_ok(stack, {"-c", "user.name=" + author, "-c", "user.email=mcp@optum.invalid", "commit", "-q", "-m", "polish: session summary"});
                       return {{"written", "POLISH-SUMMARY.md"}, {"commit", trim(git_ok(stack, {"rev-parse", "HEAD"}))}, {"gate_passed", g.value("passed", false)},
                               {"structure_same", st.is_object() ? json(st.value("same", false)) : json(nullptr)}, {"changes", ch["commits"].size()}};
                     }});
  }
  return tools;
}

}  // namespace optum
