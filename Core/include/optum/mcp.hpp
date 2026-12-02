#pragma once
// optum mcp: the Workshop's MCP servers (Model Context Protocol: JSON-RPC 2.0, one message per line
// on stdin and stdout). Every tool call is appended to the audit chain (optum audit) with who made
// it, the tool and its arguments: an intent before the call runs (if it can't be written, the call
// doesn't run), and the outcome after, under the same operation id. If the outcome can't be written,
// the caller is told the operation ran (or failed) and its id, never that it safely didn't happen.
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
//
// optum mcp polish: the polish session, after the gate (docs/plans/polish-layer.md), on one stack (a
// git repository) and one working branch, made from the current commit when the session opens.
//   files, read      the stack's tracked files; secrets (.env, keys, secrets folders) and recordings
//                    (*.jsonl with values) are never served
//   gate             the security check (optum check-service) on the stack, and provenance for each
//                    generated service in it
//   test             the stack's own tests (the command given when the session opens)
//   write            a file on the working branch, committed with the reason, and logged in the
//                    service's polish.jsonl (provenance reads it). Refused: anything outside the
//                    stack, .git, secrets, the access policy and security settings (the customer's),
//                    and what generation reads (plan.json, answers.json): polish doesn't go back
//   structure        the structure check: the stack's graph at the session's start against now;
//                    names and places only, or a behaviour change the replay must agree with
//   changes          the session so far: the working branch's commits and files changed
//   summary          the session's end: POLISH-SUMMARY.md (each change and why, the gate, the
//                    structure check), committed to the working branch for the reviewers
// No tool approves, merges or pushes: a person does.

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "optum/ir.hpp"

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
// Operations whose intent is in the chain with no outcome: their end is unknown (the process died, or
// the outcome couldn't be written). Each with its op id, when, the tool and its arguments. mcp_serve
// lists them on stderr when it starts.
std::vector<nlohmann::json> mcp_unfinished(const std::filesystem::path& audit_log);

void mcp_serve(const McpServer& server, std::istream& in, std::ostream& out);

struct McpSetupOptions {
  std::filesystem::path answers;     // the company answers file (created if missing)
  std::filesystem::path recordings;  // the recordings folder
};
std::vector<McpTool> mcp_setup_tools(const McpSetupOptions& opt);

struct McpPolishOptions {
  std::filesystem::path stack;   // the stack: a git repository, clean
  std::string branch;            // the working branch (made from HEAD if missing; checked out)
  std::string test_command;      // the stack's tests, run in the stack (split on spaces, no shell); empty: none
  std::string actor;             // in the commits' author name
  std::vector<std::filesystem::path> stores;  // function stores, for provenance's origins and licences
  // Builds the system graph of a folder (the CLI's frontends): for the structure tool. Unset: no tool.
  std::function<Graph(const std::filesystem::path&)> build_graph;
};
// Opens the session (the working branch checked out) and returns its tools. Throws IrError if the
// stack isn't a clean git repository.
std::vector<McpTool> mcp_polish_tools(const McpPolishOptions& opt);

}  // namespace optum
