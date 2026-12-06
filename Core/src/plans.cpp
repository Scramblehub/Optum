#include "optum/plans.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

#include "optum/text.hpp"

namespace optum {

using nlohmann::json;

namespace {

// A number, or null when it isn't one.
json num(const json& v) { return v.is_number() ? v : json(); }

// A step: what to do, to which tool, by when, and what it saves a month once done.
json step(const std::string& id, const std::string& kind, const std::string& tool, const json& done, json saves = json(), json by = json(),
          const std::string& into = "") {
  json s = {{"id", id}, {"step", kind}, {"tool", tool}, {"by", by}, {"saves", num(saves)}, {"done", done.value(id, json())}};
  if (!into.empty()) s["into"] = into;
  return s;
}

}  // namespace

namespace {

// The time: how long goes on the tools included, how often the person switches between them, and how much of
// it is back-and-forth. Measured from the scan (detect); nothing estimated from a guessed cost per switch.
json time_of(const PlansInputs& in, const json& findings) {
  std::set<std::string> included;
  double hours = 0;
  long long active_days = 0;
  std::map<std::string, double> hours_of;
  for (const auto& t : member(in.dashboard, "tools"))
    if (t.value("decision", json()) == "include") {
      const std::string v = t.value("vendor", "");
      included.insert(v);
      hours_of[v] = t.value("hours", json(0)).is_number() ? t["hours"].get<double>() : 0;
      hours += hours_of[v];
    }
  active_days = member(in.dashboard, "active_days").is_number() ? in.dashboard["active_days"].get<long long>() : 0;
  const double weeks = std::max<double>(1, static_cast<double>(member(in.dashboard, "weeks").size()));
  const auto round1 = [](double x) { return std::round(x * 10) / 10; };
  const auto round2 = [](double x) { return std::round(x * 100) / 100; };  // hours: the page shows minutes
  long long switches = 0;
  double back_seconds = 0;
  json pairs = json::array();
  for (const auto& p : in.switches.is_array() ? in.switches : json::array()) {
    if (!included.count(p.value("a", "")) || !included.count(p.value("b", ""))) continue;  // personal and skipped tools: never counted
    switches += p.value("switches", 0LL);
    back_seconds += p.value("back_and_forth_seconds", 0.0);
    if (pairs.size() < 5)
      pairs.push_back({{"a", p["a"]}, {"b", p["b"]}, {"switches", p.value("switches", 0LL)}, {"days", p.value("days", 0LL)},
                       {"back_and_forth", p.value("back_and_forth", 0LL)}, {"minutes_week", round1(p.value("back_and_forth_seconds", 0.0) / 60 / weeks)}});
  }
  json could_go = json::array();
  for (const auto& g : findings) {
    const std::string group = g["group"].get<std::string>();
    if (group != "unused" && group != "same_job" && group != "build") continue;
    double h = 0;
    json tools = json::array();
    for (const auto& it : g["items"]) {
      h += hours_of.count(it["vendor"].get<std::string>()) ? hours_of[it["vendor"].get<std::string>()] : 0;
      tools.push_back(it["vendor"]);
    }
    could_go.push_back({{"group", group}, {"hours_week", round2(h / weeks)}, {"tools", tools}});
  }
  return {{"weeks", static_cast<long long>(weeks)}, {"hours_week", round2(hours / weeks)}, {"switches", switches},
          {"switches_per_day", active_days > 0 ? round1(static_cast<double>(switches) / static_cast<double>(active_days)) : 0.0},
          {"pairs", pairs}, {"could_go", could_go}, {"back_minutes_week", round1(back_seconds / 60 / weeks)}};
}

// The back-and-forth a plan removes: with any of its tools, as measured, in minutes a week.
double time_back(const json& plan_tools, const json& switches, const std::set<std::string>& included, double weeks) {
  double s = 0;
  for (const auto& p : switches.is_array() ? switches : json::array()) {
    const std::string a = p.value("a", ""), b = p.value("b", "");
    if (!included.count(a) || !included.count(b)) continue;
    bool touches = false;
    for (const auto& t : plan_tools) touches = touches || t == a || t == b;
    if (touches) s += p.value("back_and_forth_seconds", 0.0);
  }
  return std::round(s / 60 / weeks * 10) / 10;
}

}  // namespace

json plans(const PlansInputs& in) {
  const json& audit = in.audit;
  const json done = in.done.is_object() ? in.done : json::object();
  if (!audit.is_object() || !audit.contains("decisions"))
    return {{"currency", json()}, {"time", time_of(in, json::array())}, {"findings", json::array()}, {"plans", json::array()}, {"saved_monthly", 0},
            {"possible_monthly", 0}};

  // The Dashboard's row for each tool: its use, price and renewal.
  std::map<std::string, json> rows;
  for (const auto& t : member(in.dashboard, "tools")) rows[t.value("vendor", "")] = t;

  // Findings: each decision, with its evidence, in its group.
  const char* const groups[] = {"unused", "same_job", "build", "keep", "decide"};
  const std::map<std::string, std::string> group_of = {{"cancel", "unused"}, {"consolidate", "same_job"}, {"build", "build"}, {"keep", "keep"}, {"decide", "decide"}};
  std::map<std::string, json> items;
  std::map<std::string, double> group_monthly;
  for (const auto& d : audit["decisions"]) {
    const std::string vendor = d.value("tool", ""), decision = d.value("decision", "decide");
    const auto g = group_of.find(decision);
    const std::string group = g == group_of.end() ? "decide" : g->second;
    const json row = rows.count(vendor) ? rows[vendor] : json::object();
    const json monthly = num(d.value("monthly", json()));
    json renews = member(row, "renews");
    if (renews.is_null() && d.contains("cost")) renews = member(d["cost"], "next_renewal");
    json item = {{"vendor", vendor}, {"why", d.value("why", "")}, {"monthly", monthly}, {"hours", member(row, "hours")},
                 {"active_days", member(row, "active_days")}, {"last_used", member(row, "last_used")}, {"renews", renews}};
    if (d.contains("into")) item["into"] = d["into"];
    if (d.contains("also")) item["also"] = d["also"];
    if (monthly.is_number()) group_monthly[group] += monthly.get<double>();
    items[group].push_back(item);
  }
  json findings = json::array();
  for (const char* g : groups)
    if (items.count(g))
      findings.push_back({{"group", g}, {"monthly", group_monthly.count(g) ? json(money(group_monthly[g])) : json()}, {"items", items[g]}});

  // Plans: the steps to each saving. Cancelling first, soonest renewal first: those have a date.
  json cancels = json::array(), merges = json::array(), seats = json::array(), build_steps = json::array(), build_tools = json::array();
  double build_monthly = 0;
  for (const auto& g : findings)
    for (const auto& it : g["items"]) {
      const std::string v = it["vendor"].get<std::string>();
      const json& m = it["monthly"];
      if (g["group"] == "unused") {
        cancels.push_back({{"id", "cancel:" + v}, {"kind", "cancel"}, {"tools", {v}}, {"monthly", m},
                           {"steps", {step("cancel:" + v, "cancel", v, done, m, it["renews"])}}});
      } else if (g["group"] == "same_job") {
        const std::string into = it.value("into", "");
        merges.push_back({{"id", "consolidate:" + v}, {"kind", "consolidate"}, {"tools", {v}}, {"monthly", m},
                          {"steps", {step("move:" + v, "move", v, done, json(), json(), into), step("cancel:" + v, "cancel", v, done, m, it["renews"])}}});
      } else if (g["group"] == "keep" && it.contains("also")) {
        seats.push_back({{"id", "seats:" + v}, {"kind", "seats"}, {"tools", {v}}, {"monthly", json()}, {"steps", {step("seats:" + v, "seats", v, done)}}});
      } else if (g["group"] == "build") {
        build_tools.push_back(v);
        if (m.is_number()) build_monthly += m.get<double>();
        build_steps.push_back(step("cancel:" + v, "cancel", v, done, m, it["renews"]));
      }
    }
  std::stable_sort(cancels.begin(), cancels.end(), [](const json& a, const json& b) {
    const json &x = a["steps"][0]["by"], &y = b["steps"][0]["by"];
    if (x.is_string() != y.is_string()) return x.is_string();  // dated first
    return x.is_string() && x.get<std::string>() < y.get<std::string>();
  });
  json list = json::array();
  for (auto* part : {&cancels, &merges, &seats})
    for (auto& p : *part) list.push_back(std::move(p));
  if (!build_tools.empty()) {
    json steps = {step("build:brief", "brief", "", done), step("build:trial", "trial", "", done)};
    for (auto& s : build_steps) steps.push_back(std::move(s));
    list.push_back({{"id", "build"}, {"kind", "build"}, {"tools", build_tools}, {"monthly", build_monthly > 0 ? json(money(build_monthly)) : json()},
                    {"steps", steps}});
  }

  // What's done, what it saves, and the time it gives back.
  const json time = time_of(in, findings);
  std::set<std::string> included;
  for (const auto& t : member(in.dashboard, "tools"))
    if (t.value("decision", json()) == "include") included.insert(t.value("vendor", ""));
  double saved = 0, possible = 0;
  for (auto& p : list) {
    p["time_back_week"] = time_back(p["tools"], in.switches, included, static_cast<double>(time["weeks"].get<long long>()));
    bool all = true;
    for (const auto& s : p["steps"]) {
      all = all && !s["done"].is_null();
      if (s["saves"].is_number()) {
        possible += s["saves"].get<double>();
        if (!s["done"].is_null()) saved += s["saves"].get<double>();
      }
    }
    p["done"] = all;
  }
  return {{"currency", audit.value("currency", json())}, {"time", time}, {"findings", findings}, {"plans", list},
          {"saved_monthly", money(saved)}, {"possible_monthly", money(possible)}};
}

}  // namespace optum
