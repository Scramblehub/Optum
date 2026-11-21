#pragma once
// optum plan-service: what a replacement for one component must do, with evidence (docs/plans/
// generator.md, slice G1). The plan comes before any code: its trigger, its steps (calls to the
// kept systems, in order), where every value each step sends comes from, and the questions a
// person must answer where the evidence stops. Nothing in it is invented.
//
// Value-flow inference: the recordings tie each call to its case (an order) by evidence, and
// each value a call sends is tested, case by case, against what the case and the earlier steps
// hold: a copy of a case field, a pattern around one ("order " + id), the result of an earlier
// step (a lookup), or a constant. Arithmetic (sums, rates) is never inferred.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

namespace optum {

struct PlanInputs {
  nlohmann::ordered_json model;          // optum model -f json
  std::filesystem::path recordings;      // folder of <tool>.jsonl
  std::filesystem::path deployment;      // what runs where (the target's clients)
  std::string target;                    // a component id, e.g. n8n:orders-to-accounting
};

nlohmann::ordered_json plan_service(const PlanInputs& in);
std::string plan_markdown(const nlohmann::ordered_json& plan);

}  // namespace optum
