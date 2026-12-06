#include "optum/plans.hpp"

#include <algorithm>
#include <map>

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

json plans(const PlansInputs& in) {
  const json& audit = in.audit;
  const json done = in.done.is_object() ? in.done : json::object();
  if (!audit.is_object() || !audit.contains("decisions"))
    return {{"currency", json()}, {"findings", json::array()}, {"plans", json::array()}, {"saved_monthly", 0}, {"possible_monthly", 0}};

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

  // What's done, and what it saves.
  double saved = 0, possible = 0;
  for (auto& p : list) {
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
  return {{"currency", audit.value("currency", json())}, {"findings", findings}, {"plans", list},
          {"saved_monthly", money(saved)}, {"possible_monthly", money(possible)}};
}

}  // namespace optum
