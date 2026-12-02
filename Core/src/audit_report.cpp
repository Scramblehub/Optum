// optum audit-report: Optum Audit as one document (audit_report.hpp).
#include "optum/audit_report.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <sstream>

namespace optum {
namespace {

using nlohmann::json;
using ojson = nlohmann::ordered_json;

double money(double v) { return std::round(v * 100.0) / 100.0; }

std::string words(const std::string& s) {
  std::string out;
  for (char c : s) out += std::isalnum(static_cast<unsigned char>(c)) ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : ' ';
  return out;
}

long day_of(const std::string& s) {
  int y = 0, m = 0, d = 0;
  if (std::sscanf(s.c_str(), "%4d-%2d-%2d", &y, &m, &d) != 3) return -1;
  y -= m <= 2;
  const long era = (y >= 0 ? y : y - 399) / 400;
  const long yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

double monthly_of(const json& t) { return t.contains("cost") && t["cost"]["monthly"].is_number() ? t["cost"]["monthly"].get<double>() : 0.0; }

}  // namespace

ojson audit_report(const AuditReportInputs& in) {
  const json& disc = in.discovery;
  const json tools = disc.value("tools", json::array());
  const std::string cur = disc.value("currency", "");
  const long today = day_of(disc.value("as_of", ""));
  auto tool_by = [&](const std::string& name) -> const json* {
    for (const auto& t : tools)
      if (words(t.value("vendor", "")) == words(name)) return &t;
    return nullptr;
  };

  ojson stages = ojson::array();
  // Each tool's saving is counted once, under its strongest action: cancelled (its whole bill), else
  // dropped in a consolidation (its whole bill), else its unused seats. Worked out in that order,
  // shown cheapest to act on first.
  std::map<std::string, std::string> counted;  // tool (words) -> the stage that counts it
  std::set<std::string> kept_by_consolidation;
  ojson rightsize_stage, cancel_stage, consolidate_stage;
  // 2. Cancel what is paid for and not used: discovered with no active user, or a paid system the
  // model saw nothing call.
  {
    ojson items = ojson::array();
    double saving = 0;
    std::set<std::string> listed;
    for (const auto& t : tools)
      if (t.contains("users") && t["users"]["active"].get<long>() == 0 && monthly_of(t) > 0) {
        saving += monthly_of(t);
        listed.insert(words(t["vendor"].get<std::string>()));
        counted[words(t["vendor"].get<std::string>())] = "cancel what isn't used";
        items.push_back({{"tool", t["vendor"]}, {"monthly", monthly_of(t)}, {"why", "nobody signed in within the window"}, {"basis", "discover: sign-ins and expenses"}});
      }
    if (in.model.contains("simplicity"))
      for (const auto& p : in.model["simplicity"]["services_paid_for"].value("paid", json::array()))
        if (!p.value("used", true) && !listed.count(words(p.value("system", "")))) {
          const json* t = tool_by(p.value("system", ""));
          const double m = t ? monthly_of(*t) : 0;
          saving += m;
          counted[words(p.value("system", ""))] = "cancel what isn't used";
          items.push_back({{"tool", p["system"]}, {"monthly", t ? json(m) : json(nullptr)}, {"why", "nothing called it in the recorded window"},
                           {"basis", std::string("model: recordings") + (t ? "; cost: discover" : "; no cost found for it")}});
        }
    if (!items.empty())
      cancel_stage = {{"stage", "cancel what isn't used"}, {"effort", "none: cancel before the renewal"}, {"monthly_saving", money(saving)},
                      {"items", items}, {"basis", "discover and model, per item"}};
  }
  // 3. Consolidate tools that do the same job (two CRMs): keep the most used, drop the others. Among
  // the tools not cancelled: a cancelled one is counted there already.
  {
    std::map<std::string, std::vector<const json*>> by_category;
    for (const auto& t : tools)
      if (!t.value("category", "").empty() && !counted.count(words(t.value("vendor", "")))) by_category[t["category"].get<std::string>()].push_back(&t);
    ojson items = ojson::array();
    double saving = 0;
    for (auto& [cat, ts] : by_category) {
      if (ts.size() < 2) continue;
      std::stable_sort(ts.begin(), ts.end(), [](const json* a, const json* b) {
        const long ua = a->contains("users") ? (*a)["users"]["active"].get<long>() : 0, ub = b->contains("users") ? (*b)["users"]["active"].get<long>() : 0;
        return ua != ub ? ua > ub : monthly_of(*a) > monthly_of(*b);
      });
      ojson drop = ojson::array();
      double s = 0;
      for (std::size_t i = 1; i < ts.size(); ++i) {
        drop.push_back((*ts[i])["vendor"].get<std::string>()), s += monthly_of(*ts[i]);
        counted[words((*ts[i])["vendor"].get<std::string>())] = "consolidate tools doing the same job";
      }
      kept_by_consolidation.insert(words((*ts[0])["vendor"].get<std::string>()));
      saving += s;
      items.push_back({{"category", cat}, {"keep", (*ts[0])["vendor"]}, {"drop", drop}, {"monthly", money(s)},
                       {"basis", "discover: the catalog's category; kept: the most active users, then the dearest"}});
    }
    if (!items.empty())
      consolidate_stage = {{"stage", "consolidate tools doing the same job"}, {"effort", "a migration: Optum's link and replay prove it"},
                           {"monthly_saving", money(saving)}, {"items", items}, {"basis", "discover, per item"}};
  }
  // 1. Right-size seats: no build, at the next renewal (or now, for monthly plans). Not on a tool
  // cancelled or dropped (its whole bill is counted there), nor on the one a consolidation keeps (its
  // spare seats may take the dropped tools' users).
  {
    ojson items = ojson::array();
    double saving = 0;
    for (const auto& t : tools) {
      const std::string w = words(t.value("vendor", ""));
      if (!t.contains("seats") || t["seats"]["unused"].get<long>() <= 0 || counted.count(w) || kept_by_consolidation.count(w)) continue;
      const double m = monthly_of(t) > 0 ? std::min(t["seats"]["unused_monthly"].get<double>(), monthly_of(t)) : t["seats"]["unused_monthly"].get<double>();
      saving += m;
      counted[w] = "right-size seats";
      items.push_back({{"tool", t["vendor"]}, {"unused_seats", t["seats"]["unused"]}, {"of", t["seats"]["paid"]}, {"monthly", money(m)},
                       {"by", t.contains("cost") ? t["cost"]["next_renewal"] : json(nullptr)}, {"basis", t["seats"]["basis"]}});
    }
    if (!items.empty())
      rightsize_stage = {{"stage", "right-size seats"}, {"effort", "none: an admin change, by the renewal date"}, {"monthly_saving", money(saving)},
                         {"items", items}, {"basis", "discover: seats paid minus the users active in the window"}};
  }
  for (ojson* st : {&rightsize_stage, &cancel_stage, &consolidate_stage})
    if (!st->is_null()) stages.push_back(std::move(*st));
  // 4. Glue that could go: work done twice, or code nothing needs (the model's classes).
  ojson overlap = ojson::array();
  if (in.model.contains("components")) {
    ojson items = ojson::array();
    for (const auto& c : in.model["components"]) {
      const std::string cls = c["replaceability"].value("class", "");
      if (cls == "independently_removable" || cls == "replaceable_after_dependents_change")
        items.push_back({{"component", c["id"]}, {"class", cls}, {"reason", c["replaceability"].value("reason", "")},
                         {"confidence", c["replaceability"].value("confidence", "")}});
    }
    if (!items.empty())
      stages.push_back({{"stage", "retire the glue that could go"}, {"effort", "Optum's stages: plan, replay, two approvals"}, {"monthly_saving", nullptr},
                        {"saves", "maintenance and failure points, not a bill (unless its host or tool is paid for)"}, {"items", items},
                        {"basis", "model: replaceability, from code, recordings and the deployment"}});
    for (const auto& cap : in.model.value("capabilities", json::array())) {
      const std::size_t n = cap.value("implementations", json::array()).size() + cap.value("outside_the_code", json::array()).size();
      if (n > 1) {
        ojson who = ojson::array();
        for (const auto& im : cap["implementations"]) who.push_back(im["component"].get<std::string>());
        for (const auto& o : cap.value("outside_the_code", json::array())) who.push_back(o["actor"].get<std::string>());
        overlap.push_back({{"capability", cap["name"]}, {"case", cap.value("case", "")}, {"done_by", who}, {"basis", "model: capabilities matched by what is done to which data"}});
      }
    }
  }
  double potential = 0;
  for (const auto& s : stages)
    if (s["monthly_saving"].is_number()) potential += s["monthly_saving"].get<double>();

  // The renewals calendar.
  ojson renewals = ojson::array();
  for (const auto& t : tools)
    if (t.contains("cost") && t["cost"]["next_renewal"].is_string()) {
      const long d = day_of(t["cost"]["next_renewal"].get<std::string>());
      if (today < 0 || (d >= today && d - today <= in.renewals_days))
        renewals.push_back({{"tool", t["vendor"]}, {"renews", t["cost"]["next_renewal"]}, {"cadence", t["cost"]["cadence"]}, {"monthly", t["cost"]["monthly"]}});
    }
  std::stable_sort(renewals.begin(), renewals.end(), [](const ojson& a, const ojson& b) { return a["renews"].get<std::string>() < b["renews"].get<std::string>(); });

  ojson out = ojson::object();
  out["title"] = "Optum Audit" + (in.company.empty() ? std::string() : ": " + in.company);
  out["as_of"] = disc.value("as_of", json(nullptr));
  out["currency"] = cur;
  const json sm = disc.value("summary", json::object());
  out["summary"] = {{"tools", sm.value("tools", 0)}, {"undeclared", sm.value("undeclared", 0)}, {"monthly_spend", sm.value("monthly_spend", 0.0)},
                    {"unused_seats_monthly", sm.value("unused_seats_monthly", 0.0)}, {"potential_monthly_saving", money(potential)},
                    {"potential_yearly_saving", money(potential * 12)},
                    {"counted", "each tool once, under its strongest action: cancelled, else dropped in a consolidation, else its unused seats"},
                    {"basis", "discover (sign-ins, expenses, egress, seats)" + std::string(in.model.is_object() && !in.model.empty() ? " and model (code and recordings)" : "")}};
  out["tools"] = tools;
  ojson undeclared = ojson::array();
  for (const auto& t : tools)
    if (!t.value("declared", true)) undeclared.push_back(t["vendor"].get<std::string>());
  out["undeclared"] = undeclared;
  out["renewals"] = renewals;
  out["overlap"] = overlap;
  if (in.model.contains("simplicity")) out["usage"] = in.model["simplicity"]["services_paid_for"];
  if (in.model.contains("usage") && !in.model["usage"].is_null()) out["feature_usage"] = in.model["usage"];
  if (in.ledger.is_object() && in.ledger.contains("baselines"))
    out["ledger"] = {{"baselines", in.ledger["baselines"]}, {"months", in.ledger.value("months", json::array())}};
  out["stages"] = stages;
  out["unknown"] = disc.value("unknown", json::array());
  return out;
}

std::string audit_report_markdown(const ojson& r) {
  std::ostringstream s;
  const std::string cur = r.value("currency", "");
  const auto& sm = r["summary"];
  s << "# " << r["title"].get<std::string>() << "\n\n";
  if (r["as_of"].is_string()) s << "As of " << r["as_of"].get<std::string>() << ". ";
  s << sm["tools"].dump() << " tools found, " << sm["undeclared"].dump() << " that nobody declared; " << sm["monthly_spend"].dump() << " " << cur
    << " a month on them. **Potential saving: " << sm["potential_monthly_saving"].dump() << " " << cur << " a month (" << sm["potential_yearly_saving"].dump()
    << " a year)**, from the stages below, each tool counted once. Basis: " << sm["basis"].get<std::string>() << ".\n\n## Proposed stages, cheapest to act on first\n\n";
  int k = 0;
  for (const auto& st : r["stages"]) {
    s << ++k << ". **" << st["stage"].get<std::string>() << "**: "
      << (st["monthly_saving"].is_number() ? st["monthly_saving"].dump() + " " + cur + " a month" : st.value("saves", "")) << ". Effort: " << st["effort"].get<std::string>()
      << ".\n";
    for (const auto& it : st["items"]) s << "   - " << it.dump() << "\n";
  }
  if (!r["renewals"].empty()) {
    s << "\n## Renewals coming\n\n| Tool | Renews | Cadence | Monthly |\n|---|---|---|---|\n";
    for (const auto& x : r["renewals"])
      s << "| " << x["tool"].get<std::string>() << " | " << x["renews"].get<std::string>() << " | " << x["cadence"].get<std::string>() << " | "
        << (x["monthly"].is_number() ? x["monthly"].dump() : "–") << " |\n";
  }
  if (!r["undeclared"].empty()) {
    s << "\n## Tools nobody declared\n\n";
    for (const auto& x : r["undeclared"]) s << "- " << x.get<std::string>() << "\n";
  }
  if (!r["overlap"].empty()) {
    s << "\n## Work done more than once\n\n";
    for (const auto& o : r["overlap"]) s << "- " << o["capability"].get<std::string>() << " (" << o["case"].get<std::string>() << "): " << o["done_by"].dump() << "\n";
  }
  s << "\n## Every tool\n\n| Tool | Declared | Monthly | Users (active) | Unused seats |\n|---|---|---|---|---|\n";
  for (const auto& t : r["tools"])
    s << "| " << t["vendor"].get<std::string>() << " | " << (t.value("declared", false) ? "yes" : "no") << " | "
      << (t.contains("cost") && t["cost"]["monthly"].is_number() ? t["cost"]["monthly"].dump() : "–") << " | "
      << (t.contains("users") ? t["users"]["seen"].dump() + " (" + t["users"]["active"].dump() + ")" : "–") << " | "
      << (t.contains("seats") ? t["seats"]["unused"].dump() + " of " + t["seats"]["paid"].dump() : "–") << " |\n";
  return s.str();
}

}  // namespace optum
