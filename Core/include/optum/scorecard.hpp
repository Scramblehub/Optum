#pragma once
// optum scorecard: every number Optum produces, in one place, each with its basis, its source and
// which way is better, and how it moved since the last scorecard (docs/scorecard.md).
//
// Optum's numbers come from several reports (the model's simplicity figures and service usage,
// optum link, optum cost, optum replay, optum proposal, optum score). Each is honest on its own;
// spread out, nobody sees them together or over time. The scorecard reads whichever reports it's
// given, lists their numbers side by side, and, with a history file, appends this run and shows the
// change from the previous one. It computes nothing new: every value is copied from its report.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace optum {

struct ScorecardInputs {
  std::string label;                                   // what this scorecard is of (a stage, a date)
  std::optional<nlohmann::ordered_json> model;         // optum model -f json
  std::optional<nlohmann::ordered_json> link;          // optum link (people across systems)
  std::optional<nlohmann::ordered_json> cost;          // optum cost -f json
  std::vector<nlohmann::ordered_json> replays;         // optum replay run -f json
  std::optional<nlohmann::ordered_json> proposal;      // optum proposal -f json
  std::vector<std::pair<std::string, nlohmann::ordered_json>> scores;  // name -> optum score --json
  std::vector<nlohmann::ordered_json> history;         // earlier scorecards (oldest first)
};

// {"label", "metrics": [{group, name, value, unit, better, basis, source, previous, change, trend}],
//  "groups": [...], "inputs": [...]}. Throws IrError when nothing is given.
nlohmann::ordered_json build_scorecard(const ScorecardInputs& in);
std::string scorecard_markdown(const nlohmann::ordered_json& card);

}  // namespace optum
