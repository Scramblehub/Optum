#pragma once
// The app's Dashboard: what Optum knows so far, joined in one place. Use comes from the scan (browser
// sessions, bucketed into weeks); prices, verdicts and renewals from the last report (its audit.json).
// The page only draws what this returns: the joins, the sums and what needs attention are decided here.
//
// Tools the person marked personal or skipped never appear. Undecided ones do, marked so.

#include <nlohmann/json.hpp>
#include <string>

namespace optum {

struct DashboardInputs {
  nlohmann::json detected;  // detected.json: detected[], sessions[] (vendor, start, seconds), window_days
  nlohmann::json tools;     // the app's tools: vendor, category, decision (include/exclude/personal/""), added
  nlohmann::json audit;     // the last report's audit.json, or null
  std::string as_of;        // YYYY-MM-DD: the last day counted
  int weeks = 13;           // 13 weeks: the scan's 90 days
};

// {as_of, weeks: [week start dates], weekly_hours: [...], hours, active_days, counts: {...},
//  tools: [{vendor, category, decision, added, hours, active_days, last_used, weekly_hours, monthly, action,
//           renews, per_hour (the window's bill over its hours; null under an hour of use)}],
//  money: {currency, monthly_spend, saving_monthly, build_saving_monthly} | null,
//  attention: [{kind, vendor, monthly, date, count}]}
// attention kinds: "cancel_before" (to cancel, renews within 14 days), "cancel" (to cancel), "paid_unused"
// (paid for, under an hour of use in the window), "undecided" (count), "no_prices" (no report with a statement yet).
nlohmann::json dashboard(const DashboardInputs& in);

}  // namespace optum
