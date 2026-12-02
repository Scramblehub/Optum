// optum mcp: the Workshop's MCP servers (mcp.hpp).
#include "optum/mcp.hpp"

#include <fstream>
#include <iostream>
#include <set>

#include "optum/answers.hpp"
#include "optum/audit.hpp"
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
    json result;
    bool failed = false;
    try {
      result = tool->call(args);
    } catch (const std::exception& e) {
      result = std::string(e.what());
      failed = true;
    }
    if (!server.audit_log.empty())
      audit_append(server.audit_log, server.actor, "mcp " + server.name + " " + name, server.subject,
                   {{"arguments", args}, {"failed", failed}, {"error", failed ? result : json()}});
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", text_result(result, failed)}};
  }
  return rpc_error(id, -32601, "no method \"" + method + "\"");
}

void mcp_serve(const McpServer& server, std::istream& in, std::ostream& out) {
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

}  // namespace optum
