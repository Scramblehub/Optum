#include "optum/dashboard.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <vector>

namespace optum {

using nlohmann::json;

namespace {

// Days since 1970-01-01 for a civil date, and back (Howard Hinnant's algorithms).
long long days_from_civil(long long y, long long m, long long d) {
  y -= m <= 2;
  const long long era = (y >= 0 ? y : y - 399) / 400;
  const long long yoe = y - era * 400;
  const long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

std::string civil_from_days(long long z) {
  z += 719468;
  const long long era = (z >= 0 ? z : z - 146096) / 146097;
  const long long doe = z - era * 146097;
  const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const long long mp = (5 * doy + 2) / 153;
  const long long d = doy - (153 * mp + 2) / 5 + 1;
  const long long m = mp + (mp < 10 ? 3 : -9);
  const long long y = yoe + era * 400 + (m <= 2);
  char b[32];
  std::snprintf(b, sizeof b, "%04d-%02d-%02d", static_cast<int>(y), static_cast<int>(m), static_cast<int>(d));
  return b;
}

// The day of a "YYYY-MM-DD..." string, or false.
bool day_of(const std::string& s, long long* out) {
  int y = 0, m = 0, d = 0;
  if (s.size() < 10 || std::sscanf(s.c_str(), "%4d-%2d-%2d", &y, &m, &d) != 3 || m < 1 || m > 12 || d < 1 || d > 31) return false;
  *out = days_from_civil(y, m, d);
  return true;
}

double round2(double x) { return std::round(x * 100.0) / 100.0; }

json num_or_null(const json& v) { return v.is_number() ? json(round2(v.get<double>())) : json(); }

}  // namespace

json dashboard(const DashboardInputs& in) {
  const int W = std::max(1, in.weeks);
  long long today = 0;
  if (!day_of(in.as_of, &today)) today = 0;
  const long long first = today - 7LL * W + 1;  // the first day counted: W whole weeks ending today

  json weeks = json::array();
  for (int i = 0; i < W; ++i) weeks.push_back(civil_from_days(first + 7LL * i));

  // Which tools show: everything not marked personal or skipped.
  struct Row {
    json t;
    std::vector<double> weekly;
    std::set<long long> days;
    long long last = -1;
    double seconds = 0;
  };
  std::map<std::string, Row> rows;
  std::vector<std::string> order;
  json counts = {{"found", 0}, {"included", 0}, {"skipped", 0}, {"personal", 0}, {"undecided", 0}};
  for (const auto& t : in.tools.is_array() ? in.tools : json::array()) {
    const std::string v = t.value("vendor", ""), d = t.value("decision", "");
    if (!t.value("added", false)) counts["found"] = counts["found"].get<int>() + 1;
    const char* key = d == "include" ? "included" : d == "exclude" ? "skipped" : d == "personal" ? "personal" : "undecided";
    counts[key] = counts[key].get<int>() + 1;
    if (v.empty() || d == "exclude" || d == "personal" || rows.count(v)) continue;
    rows[v] = Row{{{"vendor", v}, {"category", t.value("category", "")}, {"decision", d.empty() ? json() : json(d)}, {"added", t.value("added", false)}},
                  std::vector<double>(W, 0.0), {}, -1, 0};
    order.push_back(v);
  }

  // Use: each browser session, by the day it started.
  std::vector<double> total(W, 0.0);
  std::set<long long> active;
  const json& det = in.detected.is_object() ? in.detected : json::object();
  for (const auto& s : det.value("sessions", json::array())) {
    auto it = rows.find(s.value("vendor", ""));
    long long day = 0;
    if (it == rows.end() || !day_of(s.value("start", ""), &day) || day < first || day > today) continue;
    const double sec = s.value("seconds", 0.0);
    const int w = static_cast<int>((day - first) / 7);
    it->second.weekly[w] += sec / 3600.0;
    it->second.seconds += sec;
    it->second.days.insert(day);
    it->second.last = std::max(it->second.last, day);
    total[w] += sec / 3600.0;
    active.insert(day);
  }

  // Prices, verdicts and renewals: the last report's.
  const bool have_audit = in.audit.is_object() && in.audit.contains("decisions");
  std::map<std::string, json> verdict;
  std::map<std::string, std::string> renews;
  json money;
  if (have_audit) {
    for (const auto& d : in.audit["decisions"]) verdict[d.value("tool", "")] = d;
    for (const auto& r : in.audit.value("renewals", json::array())) renews[r.value("tool", "")] = r.value("renews", "");
    const json& sum = in.audit.value("summary", json::object());
    const json& build = in.audit.value("if_you_build", json::object());
    if (num_or_null(sum.value("monthly_spend", json())).is_number() && sum["monthly_spend"].get<double>() > 0)
      money = {{"currency", in.audit.value("currency", "")}, {"monthly_spend", num_or_null(sum.value("monthly_spend", json()))},
               {"saving_monthly", num_or_null(sum.value("potential_monthly_saving", json()))},
               {"build_saving_monthly", num_or_null(build.value("monthly_saving", json()))}};
  }
  const double window_days = std::max(1.0, det.value("window_days", 90.0));

  json tools = json::array(), attention = json::array();
  for (const auto& v : order) {
    Row& r = rows[v];
    json t = r.t;
    json wk = json::array();
    for (double h : r.weekly) wk.push_back(round2(h));
    t["weekly_hours"] = wk;
    t["hours"] = round2(r.seconds / 3600.0);
    t["active_days"] = r.days.size();
    t["last_used"] = r.last >= 0 ? json(civil_from_days(r.last)) : json();
    const auto vit = verdict.find(v);
    const json monthly = vit != verdict.end() ? num_or_null(vit->second.value("monthly", json())) : json();
    t["monthly"] = monthly;
    t["action"] = vit != verdict.end() ? vit->second.value("decision", json()) : json();
    const auto rit = renews.find(v);
    t["renews"] = rit != renews.end() && !rit->second.empty() ? json(rit->second) : json();
    // What an hour of use costs: the window's bill over the window's hours. None without a price, or under an
    // hour of use (minutes would make a meaningless figure: "paid, barely used" says it better).
    t["per_hour"] = monthly.is_number() && monthly.get<double>() > 0 && r.seconds >= 3600
                        ? json(round2(monthly.get<double>() * (window_days / 30.4375) / (r.seconds / 3600.0)))
                        : json();
    const std::string action = t["action"].is_string() ? t["action"].get<std::string>() : "";
    const bool paid = monthly.is_number() && monthly.get<double>() > 0;
    long long rday = 0;
    if (action == "cancel" && t["renews"].is_string() && day_of(t["renews"].get<std::string>(), &rday) && rday >= today && rday - today <= 14)
      attention.push_back({{"kind", "cancel_before"}, {"vendor", v}, {"monthly", monthly}, {"date", t["renews"]}});
    else if (action == "cancel")
      attention.push_back({{"kind", "cancel"}, {"vendor", v}, {"monthly", monthly}, {"date", t["renews"]}});
    else if (paid && r.seconds < 3600 && !t["added"].get<bool>())  // under an hour in the whole window
      attention.push_back({{"kind", "paid_unused"}, {"vendor", v}, {"monthly", monthly}, {"date", json()}});
    tools.push_back(t);
  }
  // Soonest deadline first, then the biggest bill.
  std::stable_sort(attention.begin(), attention.end(), [](const json& a, const json& b) {
    const std::string da = a["date"].is_string() ? a["date"].get<std::string>() : "9999", db = b["date"].is_string() ? b["date"].get<std::string>() : "9999";
    if (da != db) return da < db;
    const double ma = a["monthly"].is_number() ? a["monthly"].get<double>() : 0, mb = b["monthly"].is_number() ? b["monthly"].get<double>() : 0;
    return ma > mb;
  });
  if (counts["undecided"].get<int>() > 0) attention.push_back({{"kind", "undecided"}, {"count", counts["undecided"]}});
  if (money.is_null() && !tools.empty()) attention.push_back({{"kind", "no_prices"}});

  // The biggest bill first, then the most used.
  std::stable_sort(tools.begin(), tools.end(), [](const json& a, const json& b) {
    const double ma = a["monthly"].is_number() ? a["monthly"].get<double>() : -1, mb = b["monthly"].is_number() ? b["monthly"].get<double>() : -1;
    if (ma != mb) return ma > mb;
    return a["hours"].get<double>() > b["hours"].get<double>();
  });

  json tw = json::array();
  double hours = 0;
  for (double h : total) {
    tw.push_back(round2(h));
    hours += h;
  }
  return {{"as_of", in.as_of}, {"weeks", weeks}, {"weekly_hours", tw}, {"hours", round2(hours)}, {"active_days", active.size()},
          {"counts", counts}, {"tools", tools}, {"money", money}, {"attention", attention}};
}

}  // namespace optum
