#pragma once
// optum mcp: the Workshop's MCP servers (Model Context Protocol: JSON-RPC 2.0, one message per line
// on stdin and stdout). Every tool call is appended to the audit chain (optum audit) with who made
// it, the tool and its arguments.
//
// optum mcp setup: the set-up session, before generation (docs/answers.md). Tools:
//   bridge, join, divide, merge   write a *proposed* workflow edit to the answers file, citing the
//                                 answer it comes from, and return its evidence in the recordings and
//                                 any warning (the same as optum bridges --answers). Never confirms:
//                                 confirming is a person's, in the answers file.
//   preview                       the bridge candidates found in the recordings, and every edit with
//                                 its evidence and status
// An edit the answers check refuses (no source, an unknown one, missing fields) isn't written: the
// call fails with the problems.

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct McpTool {
  std::string name, description;
  nlohmann::json input_schema;
  // Returns the result (shown to the model as JSON text); throws IrError to fail the call.
  std::function<nlohmann::json(const nlohmann::json& arguments)> call;
};

struct McpServer {
  std::string name;                // "optum-setup"
  std::vector<McpTool> tools;
  std::filesystem::path audit_log;  // every tool call appended (optum audit); empty: none
  std::string actor;                // who the session is for, in the audit entries
  std::string subject;              // what the session works on (the answers file, the stack)
};

// One message in, its answer out (null for a notification). Exposed for tests.
nlohmann::json mcp_handle(const McpServer& server, const nlohmann::json& message);
// The loop: reads lines from in until it closes, writes each answer as one line to out.
void mcp_serve(const McpServer& server, std::istream& in, std::ostream& out);

struct McpSetupOptions {
  std::filesystem::path answers;     // the company answers file (created if missing)
  std::filesystem::path recordings;  // the recordings folder
};
std::vector<McpTool> mcp_setup_tools(const McpSetupOptions& opt);

}  // namespace optum
