#pragma once
// optum monitors: the proposed monitors for generated services (docs/plans/services-for-teams.md,
// "Proposed monitors"), each with the evidence for its threshold. Over the hooks every generated
// service serves (/metrics, /ready) and the checks Optum already has:
//   errors      a kept system's error rate above what the recordings showed (twice it, at least 1%)
//   slow        a kept system's mean call time above the recorded p95
//   failing     cases failing (released for retry) in a run
//   stuck       claims found busy again and again: a claim stuck past its lease
//   not ready   /ready failing (a probe the customer points at it)
//   audit       the audit chain verified on a schedule (optum audit verify)
//   contract    a kept system's requests checked against its next version (optum check-requests)
// A proposal: the customer chooses which to run, sets the thresholds and owns the alerts. Written
// as JSON, or as a Prometheus rules file to adopt as is.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct MonitorsInputs {
  std::vector<std::filesystem::path> services;  // generated services (plan.json, answers.json)
  std::filesystem::path specs;                  // optum infer's output: <system>.spec.json (the evidence)
};

nlohmann::ordered_json monitors(const MonitorsInputs& in);
std::string monitors_markdown(const nlohmann::ordered_json& m);
std::string monitors_prometheus(const nlohmann::ordered_json& m);

}  // namespace optum
