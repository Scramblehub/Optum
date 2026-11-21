#pragma once
// optum console: one self-contained HTML page over a saved model (optum model -f json), with an
// optional stage state and audit log (docs/plans/builders-suite.md, "Optum's console"). No server
// and no network: the data is embedded in the page, which opens offline and can be passed around.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct ConsoleInputs {
  nlohmann::ordered_json model;           // optum model -f json
  std::filesystem::path stage_state;      // optional: the stage harness's state.json
  std::filesystem::path audit_log;        // optional: an optum audit log
  std::filesystem::path cost;             // optional: optum cost -f json
  std::vector<std::filesystem::path> replays;    // optional: optum replay run -f json, per replacement
  std::vector<std::filesystem::path> generated;  // optional: generated services' folders (plan.json, answers.json, service.py)
};

std::string console_page(const ConsoleInputs& in);

}  // namespace optum
