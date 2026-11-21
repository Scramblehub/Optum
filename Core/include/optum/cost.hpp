#pragma once
// optum cost: a stage's business case (docs/plans/phase3.md, "What it costs"). Measured facts (what
// the owned services use, from the test company) and the inputs no measurement gives (prices,
// bills, staff hours, the cost of downtime), each with its basis, become each side's monthly and
// yearly cost, line by line; the one-time cost and break-even; the decision against a margin; and
// what would flip it. A number's basis is always shown: measured, estimate, illustrative or
// assumption, and a total is only as firm as its weakest line.

#include <nlohmann/json.hpp>
#include <string>

namespace optum {

nlohmann::ordered_json cost_case(const nlohmann::json& measurements, const nlohmann::json& inputs);
std::string cost_markdown(const nlohmann::ordered_json& report);

}  // namespace optum
