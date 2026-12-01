#include "optum/cost.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <set>
#include <sstream>

#include "optum/ir.hpp"

namespace optum {
namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

double r2(double v) { return std::round(v * 100.0) / 100.0; }

const json& need(const json& j, const char* k) {
  if (!j.is_object() || !j.contains(k)) throw IrError(std::string("cost: missing \"") + k + "\"");
  return j[k];
}

}  // namespace

ojson cost_case(const json& m, const json& in) {
  const json& stage = need(in, "stage");
  const json& prices = need(in, "prices");
  const double hours = 730.0;  // a month of always-on running
  // The unit work is counted in: orders by default; a stage whose cases are something else (sign-ups)
  // names them: "volume": {"case": "sign-up", "cases_per_month": N}, and its measurements "cases": n.
  const json& vol = need(in, "volume");
  const std::string unit = vol.value("case", std::string("order"));
  const double volume = (vol.contains("cases_per_month") ? vol["cases_per_month"] : need(vol, "orders_per_month")).get<double>();
  const double share = 1.0 / std::max(1.0, stage.value("shared_by", 1.0));
  ojson lines = ojson::array();
  auto line = [&](const std::string& side, const std::string& item, double monthly, const std::string& basis, const std::string& how) {
    lines.push_back({{"side", side}, {"item", item}, {"monthly", r2(monthly)}, {"basis", basis}, {"how", how}});
    return monthly;
  };

  // Owning: running. Compute and memory as measured, scaled from the measured day to the month's
  // volume where they depend on it, priced at the host's rates, never below the smallest host.
  const json& containers = need(m, "containers");
  const double measured_cases = (m.contains("cases") ? m["cases"] : need(m, "orders")).get<double>();
  if (measured_cases <= 0)
    throw IrError("cost: the measurement saw no cases (\"cases\" or \"orders\" is 0): costs can't be scaled from nothing; measure a busier window");
  const double measured_orders = measured_cases;
  const double window_h = need(m, "window_seconds").get<double>() / 3600.0;
  double vcpu_hours = 0, gb_ram = 0;
  std::vector<std::string> parts;
  auto take = [&](const std::string& name, double weight) {
    if (!containers.contains(name)) throw IrError("cost: no measurement for " + name);
    const json& c = containers[name];
    // CPU: the busy share per order (from the measured day) times the month's orders, plus nothing
    // when idle (an always-on host is the floor below); memory: the average, held all month.
    const double cpu_per_order_h = c["cpu_avg_vcpu"].get<double>() * window_h / measured_orders;
    vcpu_hours += weight * cpu_per_order_h * volume;
    gb_ram += weight * c["mem_avg_mb"].get<double>() / 1024.0;
    parts.push_back(name + (weight < 1 ? " (share " + std::to_string(static_cast<int>(weight * 100)) + "%)" : ""));
  };
  for (const auto& s : stage["services"]) take(s.get<std::string>(), 1.0);
  for (const auto& s : stage.value("shared", json::array())) take(s.get<std::string>(), share);
  const double compute = vcpu_hours * prices["vcpu_hour"].get<double>() + gb_ram * hours * prices["gb_ram_hour"].get<double>();
  const double floor_host = prices.value("min_host_month", 0.0) * share;
  std::string joined;
  for (const auto& p : parts) joined += (joined.empty() ? "" : ", ") + p;
  double owned = 0;
  owned += line("owning", "compute and memory", std::max(compute, floor_host), "measured × estimate",
                "measured CPU per " + unit + " × " + std::to_string(static_cast<int>(volume)) + " " + unit + "s, memory held all month (" + joined +
                    "); never below the smallest host (" + (compute < floor_host ? "the floor applies" : "above the floor") + ")");
  // Storage and backups: the databases as measured, growing per case for a year.
  double db_gb = 0, backup_gb = 0;
  for (const auto& [db, d] : need(m, "databases").items()) {
    const std::string svc = d["service"].get<std::string>();
    bool ours = false;
    for (const auto& s : stage["services"]) ours = ours || s == svc;
    if (!ours) continue;
    const double cases = std::max(1.0, d["cases_handled"].get<double>());
    db_gb += (d["bytes"].get<double>() + d["bytes"].get<double>() / cases * volume * 12.0 * 0.0) / 1e9;  // size now; growth below
    const double per_case_backup = d["backup_bytes"].get<double>() / cases;
    backup_gb += per_case_backup * volume * 12.0 * prices.value("backup_copies", 1.0) / 1e9;
  }
  owned += line("owning", "storage", db_gb * prices["storage_gb_month"].get<double>(), "measured × estimate",
                "the services' databases as measured");
  owned += line("owning", "backups", backup_gb * prices["backup_gb_month"].get<double>(), "measured × estimate",
                "backup size per case (measured) × a year of cases × " + std::to_string(prices.value("backup_copies", 1)) + " copies kept");
  const json& people = need(in, "people");
  const double rate = people["hourly_rate"].get<double>();
  const double upkeep_h = people["upkeep_hours_per_month"].get<double>();
  const double people_cost = line("owning", "upkeep (people)", upkeep_h * rate, people.value("basis", "assumption"),
                                  std::to_string(upkeep_h).substr(0, 4) + " h/month × " + std::to_string(static_cast<int>(rate)) + "/h");
  owned += people_cost;
  const json& sec = need(in, "securing");
  owned += line("owning", "securing", sec["hours_per_month"].get<double>() * rate + sec.value("tooling_monthly", 0.0),
                sec.value("basis", "assumption"), "patching, scans, access reviews: hours × rate, plus tooling");
  const json& risk = need(in, "risk");
  owned += line("owning", "risk", risk["downtime_cost_per_hour"].get<double>() * risk["expected_downtime_hours_per_year"].get<double>() / 12.0,
                risk.value("basis", "assumption"), "cost of an hour down × expected hours a year, per month");
  double saas = 0;
  for (const auto& s : need(in, "saas")) {
    // A bill, or staff time the old way costs (the plan: "staff time its quirks cost"), at the same rate.
    const double monthly = s.contains("hours_per_month") ? s["hours_per_month"].get<double>() * rate : s["monthly"].get<double>();
    if (monthly < 0) throw IrError("cost: \"" + s.value("item", std::string("a SaaS line")) + "\" costs less than nothing (" + std::to_string(monthly) + ")");
    saas += line("SaaS today", s["item"].get<std::string>(), monthly, s.value("basis", "illustrative"), s.value("note", ""));
  }
  const json& once = need(in, "one_time");
  const double one_time = once["hours"].get<double>() * rate;

  // The decision, break-even, and what flips it.
  const double margin = need(in, "decision").value("margin", 0.2);
  const double saving = saas - owned;
  const bool replace = saving >= margin * saas;
  const double others = owned - people_cost;
  const double flip_hours = rate > 0 ? (saas * (1.0 - margin) - others) / rate : 0;
  ojson flips = ojson::array();
  flips.push_back("upkeep above " + std::to_string(r2(std::max(0.0, flip_hours))).substr(0, std::to_string(r2(std::max(0.0, flip_hours))).find('.') + 3) +
                  " hours a month (now " + std::to_string(upkeep_h).substr(0, 4) + ")");
  const double saas_flip = owned / (1.0 - margin);
  flips.push_back("the SaaS costing under " + std::to_string(r2(saas_flip)).substr(0, std::to_string(r2(saas_flip)).find('.') + 3) +
                  " a month (now " + std::to_string(r2(saas)).substr(0, std::to_string(r2(saas)).find('.') + 3) + ")");
  // Ten times the volume: the parts that grow with it.
  ojson report = ojson::object();
  report["stage"] = stage.value("name", "");
  report["currency"] = in.value("currency", "");
  report["lines"] = lines;
  report["monthly"] = {{"owning", r2(owned)}, {"saas", r2(saas)}, {"saving", r2(saving)}};
  report["yearly"] = {{"owning", r2(owned * 12)}, {"saas", r2(saas * 12)}, {"saving", r2(saving * 12)}};
  report["one_time"] = {{"cost", r2(one_time)}, {"basis", once.value("basis", "assumption")}, {"note", once.value("note", "")}};
  report["break_even_months"] = saving > 0 ? r2(one_time / saving) : -1;
  report["decision"] = replace ? "replace" : "keep";
  report["why"] = replace ? "owning costs " + std::to_string(static_cast<int>(std::round(100 * saving / saas))) + "% less than the SaaS, everything counted (the margin is " +
                                std::to_string(static_cast<int>(margin * 100)) + "%)"
                          : "owning doesn't beat the SaaS by the " + std::to_string(static_cast<int>(margin * 100)) + "% margin, everything counted: keep it, or group it with another stage";
  report["flips_if"] = flips;
  std::set<std::string> bases;
  for (const auto& l : lines) bases.insert(l["basis"].get<std::string>());
  // How firm, in the decision itself: a decision on made-up bills says so where it's read first.
  report["decision_firm"] = !bases.count("illustrative");
  report["firmness"] = bases.count("illustrative") ? "illustrative: some figures are made up (the test company's bills); replace them before deciding"
                       : bases.count("assumption") ? "rests on assumptions the company sets (staff hours, downtime cost)"
                                                   : "measured and quoted figures only";
  report["measured"] = {{"at", m.value("measured_at", "")}, {"window_seconds", m.value("window_seconds", 0.0)}, {"cases", m.contains("cases") ? m["cases"] : m.value("orders", json(0))}, {"case", unit}};
  return report;
}

std::string cost_markdown(const ojson& r) {
  std::ostringstream s;
  auto money = [&](const ojson& v) {
    std::ostringstream o;
    o << std::fixed << std::setprecision(2) << v.get<double>();
    return o.str();
  };
  const std::string cur = r["currency"].get<std::string>();
  s << "# Business case: " << r["stage"].get<std::string>() << "\n\n"
    << "**Decision: " << r["decision"].get<std::string>()
    << (r.value("decision_firm", true) ? "" : " (on illustrative figures: not a decision yet)") << ".** " << r["why"].get<std::string>() << ".\n\n"
    << "| | Owning | SaaS today | Saving |\n|---|---|---|---|\n"
    << "| per month | " << money(r["monthly"]["owning"]) << " | " << money(r["monthly"]["saas"]) << " | " << money(r["monthly"]["saving"]) << " |\n"
    << "| per year | " << money(r["yearly"]["owning"]) << " | " << money(r["yearly"]["saas"]) << " | " << money(r["yearly"]["saving"]) << " |\n\n"
    << "One-time: " << money(r["one_time"]["cost"]) << " " << cur << " (" << r["one_time"]["basis"].get<std::string>() << "); break-even after "
    << (r["break_even_months"].get<double>() >= 0 ? money(r["break_even_months"]) + " months" : "never") << ".\n\n"
    << "Flips if: ";
  bool first = true;
  for (const auto& f : r["flips_if"]) s << (first ? "" : "; or ") << f.get<std::string>(), first = false;
  s << ".\n\n**How firm:** " << r["firmness"].get<std::string>() << ".\n\n| Side | Item | Per month (" << cur << ") | Basis | How |\n|---|---|---|---|---|\n";
  for (const auto& l : r["lines"]) {
    s << "| " << l["side"].get<std::string>() << " | " << l["item"].get<std::string>() << " | " << money(l["monthly"]) << " | "
      << l["basis"].get<std::string>() << " | " << l["how"].get<std::string>() << " |\n";
  }
  s << "\nMeasured on the test company " << r["measured"]["at"].get<std::string>() << ": " << r["measured"]["cases"].dump()
    << " " << r["measured"]["case"].get<std::string>() << "s over " << r["measured"]["window_seconds"].dump() << " s.\n";
  return s.str();
}

}  // namespace optum
