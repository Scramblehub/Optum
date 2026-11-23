#pragma once
// optum replay: recorded days run again through a candidate service, against a mirror built from
// the recordings, and compared case by case with what the old component did (docs/plans/phase3.md,
// the what-if layer; the first slice). Nothing is sent to any system: reads are answered from the
// recordings, writes are captured. Each case is equivalent, differs (with the first difference),
// or not covered (a read the recordings can't answer); coverage is always reported, so passing on
// the covered cases is never taken for equivalence on all of them.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

#include "optum/plan.hpp"

namespace optum {

// The mirror for one target: plan_cases, as a file.
nlohmann::ordered_json replay_prepare(const PlanInputs& in);

// The plan's target and case kind into `in`, so a replay checks the same unit of work the plan was
// made for (audit W5). A target or case kind already given must agree with the plan's; it throws if not.
void replay_follow_plan(PlanInputs& in, const nlohmann::ordered_json& plan);

// Runs the service (a generated Python service folder) on the mirror; returns its calls per case.
nlohmann::json replay_run(const std::filesystem::path& service, const std::filesystem::path& mirror,
                          const std::string& python = "python3");

// Judges the calls against the old component's: {"cases": [...], "summary": {...}}.
nlohmann::ordered_json replay_compare(const nlohmann::ordered_json& mirror, const nlohmann::json& calls);
std::string replay_markdown(const nlohmann::ordered_json& report);

}  // namespace optum
