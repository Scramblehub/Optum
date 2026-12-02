#pragma once
// The company answers file: what the company tells Optum, kept as declared evidence beside what
// Optum observes (docs/answers.md). Interviews, facts (seasonal work, volumes, policies), and
// offline steps: the parts of a process that leave the software, such as fabrication between a
// CAD release and a quality inspection, which the recordings show as two separate workflows.
//
//   {"answers_version": "0.1",
//    "interviews": [{"id", "who" (a role, not a name), "when", "answers": [{"q", "a", "topics": [...]}]}],
//    "facts": [{"id", "kind", "fact", "source"}],
//    "workflow_edits": [{"id", "op", "source", "marked_by", "status": "proposed"|"confirmed", ...}]}
//
// Workflow edits change how the Workshop sees the workflows, before anything is generated. They're
// marked by hand on the processed Q&A in the set-up stage, or made with the Workshop's MCP tools,
// and only a confirmed one is applied:
//   bridge  {from, to, key, typical}: one process with a step off the software between (fabrication)
//   join    {from, to, key}: one process the software links by a key Optum didn't see
//   divide  {workflow, by: {field} | {actor: true}, parts: [{name, values}]}: two processes in one
//   merge   {workflows: [...], name}: one process done in several places (phone orders, web orders)
//
// Every fact and edit names its source: an interview's id, or "document: <what>".
//
// Bridges: Optum also looks for offline steps itself. When records of one resource (CAD releases)
// and records later created in another system (QC inspections) carry the same value in a field
// (a part number), one to one, and the second always comes after the first by more than a minute,
// that's a candidate: one process with a step off the software between them. A candidate is only a
// proposal: a person confirms it by declaring it in the answers file. A declared step is checked
// against the recordings (seen, or not seen in this window).

#include <filesystem>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace optum {

// Validates an answers file. Throws IrError with every problem found (ids, sources, offline steps).
// Returns the warnings that don't make it invalid (a "who" that looks like a person's email).
std::vector<std::string> check_answers(const nlohmann::json& answers);

struct BridgeOptions {
  std::filesystem::path recordings;
  std::optional<nlohmann::json> answers;  // its workflow edits, checked against the recordings
  long long min_pairs = 3;                // pairs needed before a candidate is proposed
  double min_gap_seconds = 60.0;          // closer than this: software already joins them
};

// {"candidates": [...], "edits": [...], "rules"}: each edit with its evidence and any warning that
// the evidence fits another op better. Each with the pairs found, the share of the
// later records joined, and the gap's median and range.
nlohmann::ordered_json find_bridges(const BridgeOptions& opt);
std::string bridges_markdown(const nlohmann::ordered_json& report);

// The answers file's workflow edits, each with its evidence in these recordings (as optum bridges
// reports them): pairs joined and the gap for a bridge or join, the records per part for a divide,
// the records per workflow for a merge.
nlohmann::ordered_json workflow_edit_evidence(const std::map<std::string, std::vector<nlohmann::json>>& by_tool,
                                              const nlohmann::json& answers, double min_gap_seconds = 60.0);

// A divide's parts, each as the recordings without the other parts' cases (a case in no part is
// left out of every part): part name -> recordings, for the model to derive each part's workflow.
std::map<std::string, std::map<std::string, std::vector<nlohmann::json>>> divide_recordings(
    const std::map<std::string, std::vector<nlohmann::json>>& by_tool, const nlohmann::json& edit);

}  // namespace optum
