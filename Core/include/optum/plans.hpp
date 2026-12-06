#pragma once
// The app's Findings and Plans, from the last Audit: what could go and why, and the steps to get there.
// Findings group the report's decisions with the evidence the Dashboard has for each tool (use, price,
// renewal). Plans turn them into steps the person ticks off; what's ticked is counted as saved. The page
// only draws what this returns: the grouping, the steps and the sums are decided here.

#include <nlohmann/json.hpp>
#include <string>

namespace optum {

struct PlansInputs {
  nlohmann::json dashboard;  // dashboard()'s output: its tools carry the use, price and renewal
  nlohmann::json audit;      // the last report's audit.json, or null (then there are no findings yet)
  nlohmann::json done;       // the steps ticked off: {step id: "YYYY-MM-DD"}
  nlohmann::json switches;   // detect's switches: [{a, b, switches, days, back_and_forth, back_and_forth_seconds}]
};

// Time, beside the money: {weeks, hours_week (in the tools included), switches, switches_per_day (on the days
// used), pairs: the five pairs switched between most [{a, b, switches, days, back_and_forth, minutes_week}],
// could_go: [{group, hours_week, tools}] (unused, same_job, build), back_minutes_week}. Each plan gets
// time_back_week: the minutes a week of back-and-forth with the tools it removes, as measured.
//
// {currency, time, findings: [{group, monthly, items: [{vendor, why, into, also, monthly, hours, active_days,
//  last_used, renews}]}], plans: [{id, kind, tools, monthly, done, steps: [{id, step, tool, into, by, saves,
//  done}]}], saved_monthly, possible_monthly}
// groups, in order: "unused" (cancel), "same_job" (consolidate), "build", "keep", "decide"; empty ones left out.
// plan kinds: "cancel" (soonest renewal first), "consolidate", "seats", "build"; step kinds: "cancel", "move"
// (what's kept in a tool, into another), "seats" (drop the unused ones), "brief" (give your AI the brief), "trial"
// (use what it built alongside, two weeks). A plan is done when all its steps are. Step ids stay the same
// from one report to the next (by tool), so what's ticked off survives a new audit.
nlohmann::json plans(const PlansInputs& in);

}  // namespace optum
