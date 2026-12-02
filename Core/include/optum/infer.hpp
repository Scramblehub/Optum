#pragma once
// optum infer: a first behaviour spec for each tool, learned from its recorded traffic
// (docs/plans/phase3.md, "Learning a tool we can't read"). Everything is evidence from traffic: a
// call counted, a field seen, a status change watched. Nothing is read from a tool's source.
//
// Input: the recording proxy's JSON lines (testco/observe/record.py), one file per tool.

#include <filesystem>
#include <map>
#include <optional>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace optum {

// /wp-json/wc/v3/orders/2026 -> /wp-json/wc/v3/orders/{}: numbers, uuids, long hex ids and
// Stripe-style ids (ch_Rk0oMioJB0GZRVq) fold to {}.
// Also business-style ids (SO00012, INV-2026-0001) where learn_id_parents found them by cardinality.
std::string template_path(std::string_view path);
// A SOAP or gRPC call read into an operation (its operation inside the body): "soap CreateOrder" or
// "grpc pkg.Service/Method", the endpoint as infer shows it, the resource (the operation's noun), and
// the request's and the answer's values as JSON. nullopt for anything else.
struct EnvelopedCall {
  std::string op, endpoint, resource, operation;  // operation: CreateOrder (SOAP), Method (gRPC)
  bool soap = false;
  nlohmann::json request, response;
};
std::optional<EnvelopedCall> enveloped_call(const nlohmann::json& record);

// Learns, from all the recordings, the places in paths that hold business-style ids: under one parent,
// five or more distinct values with a digit. load_recordings calls it; template_path uses what it found.
void learn_id_parents(const std::map<std::string, std::vector<nlohmann::json>>& by_tool);
// The resource a templated endpoint is about: its last named segment, or the name before a generic
// collection word (VIPs in /docs/{}/tables/VIPs/records).
std::string resource_name(const std::string& templated_path);

// A spec for one tool from its recordings (harness records must already be left out): operations
// (method and endpoint, or a JSON-RPC model and method) with calls, clients, statuses, the
// endpoint, the status values it sets, fields sent and received; resources and their fields; and
// status changes per resource. Key order is kept (operations by calls, most first), so the output
// reads the same every run.
nlohmann::ordered_json learn_spec(const std::vector<nlohmann::json>& records);
// The same, on records held elsewhere (no copies: a caller grouping a large recording by client).
nlohmann::ordered_json learn_spec_of(std::vector<const nlohmann::json*> records);

struct InferOptions {
  std::filesystem::path recordings;   // folder of <tool>.jsonl
  std::filesystem::path n8n;          // optional: the automation tool's exported flows
  std::set<std::string> tools;        // only these tools (empty: all)
  std::set<std::string> clients;      // only calls from these clients (empty: all)
  // optional: the tools' event feeds, normalised by an adapter (JSON lines, one event each:
  // {"tool", "at", "type", "resource", "record", "status", "request"}): the writes a tool makes by
  // itself (renewals, retries, automations), which never show in the company's traffic
  std::filesystem::path events;
  // optional: the deployment (parsed). A system whose terms (docs/plans/ip-clean-room.md) don't allow
  // observing it (only "observe": "allowed" lets it be: forbidden, unclear, no terms recorded, or not
  // in the deployment at all) has its recordings withheld, named in `withheld`.
  nlohmann::json deployment;
  std::vector<std::string>* withheld = nullptr;
};

// A system's terms for one use (observe, export, probe): "allowed", "forbidden" (unclear counts as
// forbidden), or "not recorded" when the deployment has no terms for it.
std::string terms_for(const nlohmann::json& deployment, const std::string& system, const std::string& use);

struct InferResult {
  std::vector<std::pair<std::string, nlohmann::ordered_json>> specs;  // tool -> spec, by tool name
  nlohmann::ordered_json observed;  // {"window": [...], "findings": [...]}: flows that never ran
  std::string markdown;             // the specs, for people
  std::size_t calls = 0, harness = 0;
};

// The recordings by tool, harness calls left out (counted in *harness) and the filters applied.
// A record's lifecycle fields, (field, value), "status" first: status, state, stage, phase, or a name
// ending in one of them, at its top or inside fields / properties / attributes / data.attributes;
// a short label or a small number.
std::vector<std::pair<std::string, std::string>> lifecycle_fields(const nlohmann::json& record);

// Lines a recording file couldn't be read from (cut short, garbled): skipped, and said once on stderr.
void note_skipped_lines(const std::filesystem::path& file, std::size_t skipped, std::size_t first);

std::map<std::string, std::vector<nlohmann::json>> load_recordings(const InferOptions& opts,
                                                                   std::size_t* harness = nullptr);

// Reads every recording, leaves out Optum's own harness calls, and learns a spec per tool.
// Throws IrError on unreadable files or malformed lines (with the file and line number).
InferResult infer(const InferOptions& opts);
// The same, on records already loaded (load_recordings), so a caller that needs them too loads once.
InferResult infer(const InferOptions& opts, const std::map<std::string, std::vector<nlohmann::json>>& by_tool, std::size_t harness);

}  // namespace optum
