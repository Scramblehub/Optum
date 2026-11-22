#pragma once
// optum next: the loop back. After a stage, learn the company again, the services the stage built
// included, and find the next round of waste: in what the stage built as much as in what's left
// (docs/loop-back.md).
//
// A stage removes waste and can bring its own: a new service that re-reads a whole list every ten
// minutes, an old one left running after a new one took its work, code that still writes to a tool
// the stage retired. Optum learns a built service the way it learns any code: its code and its
// traffic, with the deployment saying which client runs it ("runs") and which stage built it
// ("built"). This report reads that model and lists every finding with where it is (a service a
// stage built, the company's own code, a paid service) and how it moved since the last round (an
// earlier report, or the stage's proposal): new, still there, or gone.
//
// Nothing is computed anew: each finding is copied from the model (reads on a schedule, components
// that write nothing, code for a retired system, paid services unused or barely used) or from
// find_optimizations over the plans and the model.

#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace optum {

struct NextInputs {
  std::string label;                                  // the round, e.g. "after stage 2"
  nlohmann::ordered_json model;                       // optum model -f json of the window after the stage
  std::vector<nlohmann::ordered_json> plans;          // optum plan-service -f json on the same window (optional)
  std::optional<nlohmann::ordered_json> previous;     // the last round: an earlier optum next, or a proposal
};

// {"label", "learnt", "findings": [{kind, subject, where, evidence, gain, needs, basis, status, round}],
//  "gone", "summary"}. Throws IrError when the model has no components.
nlohmann::ordered_json build_next_round(const NextInputs& in);
std::string next_round_markdown(const nlohmann::ordered_json& round);

}  // namespace optum
