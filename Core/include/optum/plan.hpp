#pragma once
// optum plan-service: what a replacement for one component must do, with evidence (docs/plans/
// generator.md, slice G1). The plan comes before any code: its trigger, its steps (calls to the
// kept systems, in order), where every value each step sends comes from, and the questions a
// person must answer where the evidence stops. Nothing in it is invented.
//
// The case kind (what one unit of work is about: an order, a form response) is named with --case
// or chosen by evidence: the record collection the target reads whose records' unique values turn
// up in its later calls; failing that, the model's workflow case (docs/plans/generator.md).
//
// Value-flow inference: the recordings tie each call to its case (an order) by evidence, and
// each value a call sends is tested, case by case, against what the case and the earlier steps
// hold: a copy of a case field, a pattern around one ("order " + id), the result of an earlier
// step (a lookup), or a constant. Arithmetic (sums, rates) is never inferred.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct PlanInputs {
  nlohmann::ordered_json model;          // optum model -f json
  std::filesystem::path recordings;      // folder of <tool>.jsonl
  std::filesystem::path deployment;      // what runs where (the target's clients)
  std::string target;                    // a component id, e.g. n8n:orders-to-accounting
  std::vector<std::string> targets;      // or several: a capability's implementations, planned as one
  std::string capability;                // or a capability's name in the model (its implementations)
  std::string case_kind;                 // "SYSTEM RESOURCE" (e.g. "forms records"); empty: chosen by evidence
};

nlohmann::ordered_json plan_service(const PlanInputs& in);

// The per-case evidence behind a plan, for replaying it (optum replay): for each case on the main
// path, its id, the time and state (the case record as known then) the old component started from,
// the triggering event recorded for it, and every call the old component made for it (in order,
// with what it sent and got back); plus every read recorded from any client, to answer a
// candidate's reads from. Large: it's data, not a plan.
nlohmann::ordered_json plan_cases(const PlanInputs& in);
std::string plan_markdown(const nlohmann::ordered_json& plan);

}  // namespace optum
