// optum audit-report: Optum Audit as one document (audit_report.hpp).
#include "optum/audit_report.hpp"
#include "optum/text.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <sstream>

namespace optum {
namespace {

using nlohmann::json;
using ojson = nlohmann::ordered_json;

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
  std::map<std::string, std::string> dropped_into;  // tool (words) -> the tool a consolidation keeps instead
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
        items.push_back({{"tool", t["vendor"]}, {"monthly", monthly_of(t)}, {"why", "nobody used it within the window"}, {"basis", "discover: sign-ins and expenses"}});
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
        dropped_into[words((*ts[i])["vendor"].get<std::string>())] = (*ts[0])["vendor"].get<std::string>();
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

  // Each tool's decision: what the stages decided (cancel, consolidate), else its kind's path (build:
  // your own software can do the job; keep: integrate with it; decide: ask the person).
  ojson decisions = ojson::array();
  double build_monthly = 0;
  ojson build_tools = ojson::array();
  for (const auto& t : tools) {
    const std::string w = words(t.value("vendor", ""));
    const std::string path = t.value("path", "decide");
    ojson d = {{"tool", t["vendor"]}, {"category", t.value("category", "")}, {"monthly", monthly_of(t) > 0 ? ojson(money(monthly_of(t))) : ojson(nullptr)}};
    const auto c = counted.find(w);
    if (c != counted.end() && c->second == "cancel what isn't used") {
      d["decision"] = "cancel";
      d["why"] = "paid for and not used in the window";
    } else if (dropped_into.count(w)) {
      d["decision"] = "consolidate";
      d["into"] = dropped_into[w];
      d["why"] = "another tool does the same job and is used more: " + dropped_into[w];
    } else if (path == "build") {
      d["decision"] = "build";
      d["why"] = t.value("path_why", "");
      if (monthly_of(t) > 0) build_monthly += monthly_of(t);
      build_tools.push_back(t["vendor"].get<std::string>());
    } else if (path == "keep" || path == "consolidate") {
      d["decision"] = "keep";
      d["why"] = t.value("path_why", "");
      if (c != counted.end()) d["also"] = c->second;  // right-size its seats
    } else {
      d["decision"] = "decide";
      d["why"] = t.value("path_why", "not in the catalog: decide with the person what it's for");
    }
    if (t.contains("path_detail")) d["detail"] = t["path_detail"];
    if (t.contains("users")) d["users"] = t["users"];
    if (t.contains("cost")) d["cost"] = t["cost"];
    d["seen_in"] = t.value("seen_in", json::array());
    decisions.push_back(d);
  }
  out["decisions"] = decisions;
  out["if_you_build"] = {{"tools", build_tools}, {"monthly_saving", money(build_monthly)}, {"yearly_saving", money(build_monthly * 12)},
                         {"total_with_stages_monthly", money(potential + build_monthly)},
                         {"not_counted", "your own hosting and upkeep, and the time to build: not estimated"},
                         {"basis", "each build tool's monthly cost from discover; tools cancelled or consolidated are counted there, not here"}};
  // The workflows the model saw, for whoever builds the replacement.
  ojson wf = ojson::array();
  if (in.model.is_object()) {
    json kinds = in.model.value("case_kinds", json::array());
    if (kinds.empty() && in.model.contains("workflows") && in.model["workflows"].is_object() && in.model["workflows"].contains("cases"))
      kinds.push_back(in.model["workflows"]);
    for (const auto& k : kinds) {
      ojson x = {{"case", k.value("case", "")}, {"cases", k.value("cases", 0)}};
      for (const char* f : {"variants", "transitions", "by_actor", "read_then_write", "value_flows"})
        if (k.contains(f)) x[f] = ojson::parse(k[f].dump());
      wf.push_back(x);
    }
  }
  out["workflows"] = wf;
  if (in.logs.is_object() && !in.logs.empty()) out["logs"] = ojson::parse(in.logs.dump());
  return out;
}

namespace {
// Money as people write it: £1,234.50; a currency without a symbol by its code.
std::string money_text(double v, const std::string& cur) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "%.2f", std::fabs(v));
  std::string n = buf, whole = n.substr(0, n.find('.')), out;
  for (std::size_t k = 0; k < whole.size(); ++k) {
    if (k && (whole.size() - k) % 3 == 0) out += ',';
    out += whole[k];
  }
  out += n.substr(n.find('.'));
  const std::string sym = cur == "GBP" ? "£" : cur == "USD" ? "$" : cur == "EUR" ? "€" : cur == "JPY" ? "¥" : cur == "INR" ? "₹" : "";
  return (v < 0 ? "-" : "") + (sym.empty() ? out + (cur.empty() ? "" : " " + cur) : sym + out);
}
std::string money_of(const ojson& v, const std::string& cur) { return v.is_number() ? money_text(v.get<double>(), cur) : "–"; }
// 2026-12-06 -> 6 Dec 2026.
std::string date_text(const ojson& v) {
  if (!v.is_string()) return "the next renewal";
  int y = 0, m = 0, d = 0;
  if (std::sscanf(v.get<std::string>().c_str(), "%d-%d-%d", &y, &m, &d) != 3 || m < 1 || m > 12) return v.get<std::string>();
  static const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  return std::to_string(d) + " " + months[m - 1] + " " + std::to_string(y);
}
std::string names_text(const std::vector<std::string>& xs) {
  std::string out;
  for (std::size_t k = 0; k < xs.size(); ++k) out += (k == 0 ? "" : k + 1 == xs.size() ? " and " : ", ") + xs[k];
  return out;
}
}  // namespace

std::string audit_report_markdown(const ojson& r) {
  std::ostringstream s;
  const std::string cur = r.value("currency", "");
  const auto& sm = r["summary"];
  auto money = [&](const ojson& v) { return money_of(v, cur); };
  bool any_declared = false, any_cost = false;
  for (const auto& t : r["tools"]) {
    any_declared = any_declared || t.value("declared", false);
    any_cost = any_cost || (t.contains("cost") && t["cost"]["monthly"].is_number());
  }
  std::map<std::string, ojson> renews;  // tool -> its next renewal
  for (const auto& t : r["tools"])
    if (t.contains("cost") && t["cost"].contains("next_renewal")) renews[t["vendor"].get<std::string>()] = t["cost"]["next_renewal"];

  s << "# " << r["title"].get<std::string>() << "\n\n";
  if (r["as_of"].is_string()) s << "As of " << date_text(r["as_of"]) << ".\n\n";
  const ojson& b = r.contains("if_you_build") ? r["if_you_build"] : ojson();
  if (any_cost) {
    s << "**You pay about " << money(sm["monthly_spend"]) << " a month for " << sm["tools"].dump() << " tool" << (sm["tools"] == 1 ? "" : "s")
      << ". You could save " << money(sm["potential_monthly_saving"]) << " a month (" << money(sm["potential_yearly_saving"])
      << " a year) without building anything";
    if (b.is_object() && !b["tools"].empty())
      s << ", and " << money(b["total_with_stages_monthly"]) << " a month in all if you build your own software for the rest";
    s << ".**\n\n";
  } else {
    s << "**Optum found " << sm["tools"].dump() << " tool" << (sm["tools"] == 1 ? "" : "s")
      << ", but no costs: add a card or bank statement to see what they cost and what you'd save.**\n\n";
  }

  if (r.contains("decisions") && !r["decisions"].empty()) {
    s << "## What to do with each tool\n\n| Tool | What to do | Why | Monthly |\n|---|---|---|---|\n";
    for (const auto& d : r["decisions"]) {
      const std::string dec = d["decision"].get<std::string>();
      const std::string label = dec == "build" ? "Replace with your own software" : dec == "keep" ? "Keep it" : dec == "cancel" ? "Cancel it"
                              : dec == "consolidate" ? "Move to " + d.value("into", "") : "Decide what it's for";
      s << "| " << d["tool"].get<std::string>() << " | " << label << (d.contains("also") ? ", with fewer seats" : "") << " | " << d.value("why", "") << " | "
        << money(d["monthly"]) << " |\n";
    }
    s << "\n";
  }

  if (!r["stages"].empty()) {
    s << "## Start with these, cheapest first\n\n";
    int k = 0;
    for (const auto& st : r["stages"]) {
      const std::string name = st["stage"].get<std::string>();
      const std::string title = name == "right-size seats" ? "Pay for fewer seats" : name == "cancel what isn't used" ? "Cancel what you don't use"
                              : name == "consolidate tools doing the same job" ? "Use one tool per job" : name == "retire the glue that could go" ? "Retire scripts and automations that could go" : name;
      s << "### " << ++k << ". " << title;
      if (st["monthly_saving"].is_number()) s << ": saves " << money(st["monthly_saving"]) << " a month";
      s << "\n\n";
      for (const auto& it : st["items"]) {
        if (name == "right-size seats") {
          const long paid = it["of"].get<long>(), unused = it["unused_seats"].get<long>();
          s << "- **" << it["tool"].get<std::string>() << ":** you pay for " << paid << " seats and " << (paid - unused) << " are used. Drop " << unused
            << " by " << date_text(it["by"]) << " to save " << money(it["monthly"]) << " a month.\n";
        } else if (name == "cancel what isn't used") {
          const std::string tool = it["tool"].get<std::string>();
          s << "- **" << tool << "** (" << money(it["monthly"]) << " a month): " << it.value("why", "") << ". Export what you need from it, then cancel"
            << (renews.count(tool) ? " before " + date_text(renews[tool]) : std::string()) << ".\n";
        } else if (name == "consolidate tools doing the same job") {
          std::vector<std::string> drop;
          for (const auto& x : it["drop"]) drop.push_back(x.get<std::string>());
          s << "- **" << it.value("category", "") << ":** keep " << it["keep"].get<std::string>() << " (the one used most), and move what's in "
            << names_text(drop) << " into it. Saves " << money(it["monthly"]) << " a month.\n";
        } else if (name == "retire the glue that could go") {
          s << "- **" << it["component"].get<std::string>() << ":** " << it.value("reason", "") << ".\n";
        } else {
          s << "- " << it.dump() << "\n";
        }
      }
      if (st.contains("saves") && !st["monthly_saving"].is_number()) s << "\nThis saves " << st["saves"].get<std::string>() << ".\n";
      s << "\n";
    }
  }

  if (b.is_object() && !b["tools"].empty()) {
    std::vector<std::string> tools;
    for (const auto& x : b["tools"]) tools.push_back(x.get<std::string>());
    s << "## Build your own software (optional)\n\n"
      << "Your own software could do the job of " << names_text(tools) << ": " << money(b["monthly_saving"]) << " a month ("
      << money(b["yearly_saving"]) << " a year) you'd no longer pay, before your own hosting and upkeep. "
      << "Give **the brief for your AI** (`brief-for-your-ai.md`) and **the applications log** to your AI coding assistant and ask it to "
         "follow the brief. Run the new software alongside the old for a few weeks before you cancel anything.\n\n";
  }

  if (!r["renewals"].empty()) {
    s << "## Renewals coming\n\n| Tool | Renews | How often | Monthly |\n|---|---|---|---|\n";
    for (const auto& x : r["renewals"])
      s << "| " << x["tool"].get<std::string>() << " | " << date_text(x["renews"]) << " | " << x["cadence"].get<std::string>() << " | " << money(x["monthly"])
        << " |\n";
    s << "\n";
  }
  if (!r["overlap"].empty()) {
    s << "## Work done more than once\n\n";
    for (const auto& o : r["overlap"]) {
      std::vector<std::string> who;
      for (const auto& x : o["done_by"]) who.push_back(x.get<std::string>());
      s << "- **" << o["capability"].get<std::string>() << "** (" << o["case"].get<std::string>() << "): done by " << names_text(who) << ".\n";
    }
    s << "\n";
  }
  if (any_declared && !r["undeclared"].empty()) {  // only against a company's own list of what it runs
    s << "## Tools nobody declared\n\n";
    for (const auto& x : r["undeclared"]) s << "- " << x.get<std::string>() << "\n";
    s << "\n";
  }
  s << "## What this audit can't see\n\n"
    << "Optum saw what it was given, over a window of time. Tools you use rarely or pay for from another card, work that comes once a "
       "season or once a year, and work kept outside any tool won't be here. Tell your AI about them before it plans anything: the brief "
       "asks it to.\n\n";
  s << "## Every tool, in detail\n\n| Tool | Monthly | How often billed | People using it (active) | Unused seats | Seen in |\n|---|---|---|---|---|---|\n";
  for (const auto& t : r["tools"]) {
    std::vector<std::string> seen;
    for (const auto& x : t.value("seen_in", ojson::array())) seen.push_back(x.get<std::string>());
    s << "| " << t["vendor"].get<std::string>() << " | " << (t.contains("cost") ? money(t["cost"]["monthly"]) : "–") << " | "
      << (t.contains("cost") ? t["cost"].value("cadence", "–") : "–") << " | "
      << (t.contains("users") ? t["users"]["seen"].dump() + " (" + t["users"]["active"].dump() + ")" : "–") << " | "
      << (t.contains("seats") ? t["seats"]["unused"].dump() + " of " + t["seats"]["paid"].dump() : "–") << " | " << names_text(seen) << " |\n";
  }
  s << "\nBased on: " << sm["basis"].get<std::string>() << ". Every figure comes from what Optum was given; nothing is estimated.\n";
  return s.str();
}

namespace {
std::string join_list(const ojson& a, const std::string& sep = ", ") {
  std::string out;
  for (const auto& x : a) out += (out.empty() ? "" : sep) + (x.is_string() ? x.get<std::string>() : x.dump());
  return out;
}
std::string num(const ojson& v) { return v.is_number() ? v.dump() : "unknown"; }
}  // namespace

std::string audit_handoff_markdown(const ojson& r) {
  std::ostringstream s;
  const std::string cur = r.value("currency", "");
  const std::string who = r["title"].get<std::string>().size() > 13 ? r["title"].get<std::string>().substr(13) : std::string("the person");
  const auto& sm = r["summary"];
  const auto& b = r["if_you_build"];
  std::vector<const ojson*> build, keep, cut, decide;
  for (const auto& d : r["decisions"]) {
    const std::string k = d["decision"].get<std::string>();
    (k == "build" ? build : k == "keep" ? keep : k == "decide" ? decide : cut).push_back(&d);
  }

  s << "# Build your own software, save money\n\n"
    << "*A brief from Optum Audit" << (r["as_of"].is_string() ? ", as of " + r["as_of"].get<std::string>() : std::string()) << ", for "
    << who << ". Give this whole document to your AI coding assistant. It is written for the assistant: precise, complete, and longer "
       "than a person would want to read. Your own summary is the other report (`optum audit-report -f md`).*\n\n";

  s << "## 1. Your role and the goal\n\n"
    << "You are building **one application** for " << who << ", who works alone or in a very small team. Today they pay for "
    << sm["tools"].dump() << " software tools, " << num(sm["monthly_spend"]) << " " << cur << " a month in all. Optum measured which of them are used, "
    << "which do the same job twice, and which only hold records and run a workflow that ordinary software can hold. Your job:\n\n"
    << "1. **Build** the application described in section 5, so that it does the jobs of the tools marked *build* (section 3).\n"
    << "2. **Connect** it to the tools marked *keep* (section 4), through their official APIs, webhooks or exports, never by imitating them.\n"
    << "3. **Help the person move** their data across and run old and new side by side, so they can cancel the replaced subscriptions "
       "themselves, before their renewal dates (section 7).\n\n"
    << "The measure of success: the person does every piece of work they do today, in fewer places, and pays less. If you build "
    << "what's marked *build*, the subscriptions it replaces cost " << num(b["monthly_saving"]) << " " << cur << " a month ("
    << num(b["yearly_saving"]) << " a year); with the cancellations and consolidations already proposed, " << num(b["total_with_stages_monthly"])
    << " " << cur << " a month. Not counted: " << b["not_counted"].get<std::string>() << ".\n\n"
    << "**Before you plan anything, read section 9.** This audit saw a window of the person's work, not all of it. The tools and needs "
       "listed here are where to start, not the limit of what the person needs.\n\n";

  s << "## 2. Ground rules (follow every one)\n\n"
    << "1. **Never replace a tool marked *keep*.** Payments, accounting, e-signatures and the like are kept because they carry regulation, "
       "legal standing or other people; visual and creative tools (design, images and video, presentations, IDEs, meetings) are kept because "
       "generated software can't do their work. Connect to them; don't rebuild them.\n"
    << "2. **Never cancel a subscription, delete data in an old tool, or send anything to the person's contacts on your own.** Propose it; the "
       "person does it.\n"
    << "3. **Data comes across complete.** Import from each old tool's own export (CSV or JSON) or its official API. A field you don't have a "
       "place for goes into a notes field on the record, never dropped. Show the person counts before and after.\n"
    << "4. **No lock-in, including to you.** Every table can be exported to CSV and JSON from the app at any time. Use a common, boring stack the "
       "person or another assistant can maintain: one relational database (SQLite for one person, Postgres if several), one web app, "
       "server-rendered pages or a small single-page front end.\n"
    << "5. **Secrets come from the environment** (API keys for the kept tools, the database password), never from the code or the "
       "repository. Keep a `.env.example` with the names only.\n"
    << "6. **Every change to a record is kept:** who, when, before and after. Deleting is archiving, unless the person asks for a real delete "
       "(for example, a contact's request to be forgotten).\n"
    << "7. **Personal data stays minimal:** only the fields the old tools held and the work needs. Don't add tracking or analytics.\n"
    << "8. **Don't invent numbers.** Every figure in this brief names its basis; if you need one it doesn't have, ask the person.\n"
    << "9. **The planning phase isn't over until you know every need the person has,** not only the ones in this brief. Section 9 says "
       "what the audit can't have seen and what to ask. When something here is unclear or wrong for the person, ask before building around it.\n\n";

  s << "## 3. Every tool, and what to do with it\n\n"
    << "| Tool | Category | Decision | Monthly (" << cur << ") | Users seen (active) | Seen in | Why |\n|---|---|---|---|---|---|---|\n";
  for (const auto& d : r["decisions"])
    s << "| " << d["tool"].get<std::string>() << " | " << d.value("category", "") << " | " << d["decision"].get<std::string>()
      << (d.contains("into") ? " into " + d["into"].get<std::string>() : "") << " | " << num(d["monthly"]) << " | "
      << (d.contains("users") ? d["users"].value("seen", json(0)).dump() + " (" + d["users"].value("active", json(0)).dump() + ")" : "–") << " | "
      << join_list(d.value("seen_in", ojson::array())) << " | " << d.value("why", "") << " |\n";
  s << "\nDecisions: **build** (section 5 replaces it), **keep** (section 4 connects it), **cancel** and **consolidate** (section 6; "
       "nothing to build), **decide** (ask the person what it's for; section 9).\n\n";

  s << "## 4. What to keep, and how to connect it\n\n";
  if (keep.empty()) s << "Nothing is kept.\n\n";
  for (const auto* d : keep) {
    s << "### " << (*d)["tool"].get<std::string>() << " (" << d->value("category", "") << ")\n\n"
      << "- **Why it's kept:** " << d->value("why", "") << ".\n";
    if (d->contains("detail") && (*d)["detail"].contains("integrate")) s << "- **How to connect it:** " << (*d)["detail"]["integrate"].get<std::string>() << "\n";
    if (d->contains("also")) s << "- **Also:** " << (*d)["also"].get<std::string>() << " (section 6).\n";
    s << "\n";
  }

  s << "## 5. What to build\n\n"
    << "### 5.1 The application's shape: one app, a layered hierarchy\n\n"
    << "Combine every job below into **one application** with one sign-in, one search and one database. Keep the interface plain and "
       "consistent: standard components, no custom design system. Organise it in layers, each a step down from the one above:\n\n"
    << "1. **Home:** today across everything: what's due, what's new since last time (submissions, bookings, tickets, deals moved), "
       "anything waiting on the person, and links out to the kept tools. One search box that finds any record.\n"
    << "2. **Areas:** one per job the app takes over (for example Customers, Projects, Forms, Bookings, Support, Notes). Each area's landing "
       "page shows its few most useful numbers and its most recent records.\n"
    << "3. **Lists:** each kind of record as a table, with filters, sorting, saved views and a board view where records move through stages.\n"
    << "4. **Records:** one record's fields, the records related to it (a contact's deals and tickets), and a timeline of everything that "
       "happened to it, including what the kept tools reported (a payment, a signature).\n"
    << "5. **Actions:** forms to create and edit, and the workflow steps (move a deal, reply to a ticket, send for signature).\n\n"
    << "Navigation is the same on every page: Home, the areas, search. Every list and record has an export.\n\n";
  int n = 1;
  for (const auto* d : build) {
    s << "### 5." << ++n << " Replacing " << (*d)["tool"].get<std::string>() << " (" << d->value("category", "") << ")\n\n"
      << "- **Its job today:** " << d->value("why", "") << ".\n"
      << "- **Evidence of use:** "
      << (d->contains("users") ? (*d)["users"].value("seen", json(0)).dump() + " user(s) seen, " + (*d)["users"].value("active", json(0)).dump() + " active in the window"
                               : std::string("no sign-in data"))
      << "; seen in " << join_list(d->value("seen_in", ojson::array())) << "; " << num((*d)["monthly"]) << " " << cur << " a month.\n";
    if (d->contains("detail")) {
      const auto& det = (*d)["detail"];
      if (det.contains("records")) {
        s << "- **Records to model:**\n";
        for (const auto& x : det["records"]) s << "  - " << x.get<std::string>() << "\n";
      }
      if (det.contains("must_do")) {
        s << "- **It must:**\n";
        for (const auto& x : det["must_do"]) s << "  - " << x.get<std::string>() << "\n";
      }
      if (det.contains("accept")) {
        s << "- **Accepted when:**\n";
        for (const auto& x : det["accept"]) s << "  - " << x.get<std::string>() << "\n";
      }
    }
    s << "- **Moving the data:** export everything from " << (*d)["tool"].get<std::string>()
      << " (its export in settings, or its API), import it, and show the person the counts on both sides before anything else.\n";
    if (d->contains("cost") && (*d)["cost"].contains("next_renewal") && (*d)["cost"]["next_renewal"].is_string())
      s << "- **Deadline:** it renews on " << (*d)["cost"]["next_renewal"].get<std::string>()
        << "; the new app should be running alongside it well before, so the person can cancel in time.\n";
    s << "\n";
  }
  if (build.empty()) s << "No tool is marked *build*: nothing to replace with your own software yet.\n\n";

  s << "## 6. Cancel and consolidate (nothing to build)\n\n";
  if (cut.empty()) s << "Nothing.\n";
  for (const auto* d : cut)
    s << "- **" << (*d)["tool"].get<std::string>() << ":** " << (*d)["decision"].get<std::string>()
      << (d->contains("into") ? " into " + (*d)["into"].get<std::string>() : "") << ". " << d->value("why", "") << ". Saves "
      << num((*d)["monthly"]) << " " << cur << " a month. The person exports its data first and cancels it themselves.\n";
  for (const auto& st : r["stages"])
    if (st["stage"] == "right-size seats")
      for (const auto& it : st["items"])
        s << "- **" << it["tool"].get<std::string>() << ":** pay for " << (it["of"].get<long>() - it["unused_seats"].get<long>()) << " seat(s), not "
          << it["of"].dump() << ", by " << (it["by"].is_string() ? it["by"].get<std::string>() : std::string("the next renewal")) << ". Saves "
          << it["monthly"].dump() << " " << cur << " a month.\n";
  s << "\n";

  s << "## 7. Milestones, in order\n\n"
    << "1. **The data model and the imports.** Tables for every record in section 5, imports from each tool's export, the counts shown. "
       "Nothing else until the person agrees the data is all there.\n"
    << "2. **Read-only views:** Home, the areas, lists and records, over the imported data.\n"
    << "3. **Editing and the workflows:** create, edit, move through stages, the timeline, the change history.\n"
    << "4. **Connections to the kept tools** (section 4), each tested with the tool's test or sandbox mode where it has one.\n"
    << "5. **Side by side:** the person uses the new app for real work while the old tools stay on, for two to four weeks or one full cycle "
       "of their work (a month's invoicing, say). Anything the old tool did that the new app missed is fixed now.\n"
    << "6. **Cutover:** a last export and import of anything new, then the person cancels each replaced subscription before its renewal.\n\n";
  if (!r["renewals"].empty()) {
    s << "Renewal dates to plan around:\n\n";
    for (const auto& x : r["renewals"]) s << "- " << x["tool"].get<std::string>() << ": " << x["renews"].get<std::string>() << " (" << x["cadence"].get<std::string>() << ")\n";
    s << "\n";
  }

  s << "## 8. The work Optum saw\n\n";
  if (r.contains("logs")) {
    const auto& lg = r["logs"];
    s << "### The activity logs (attached, not printed here)\n\n"
      << "Two timestamped logs come with this brief, as CSV files beside it. Read both before planning: the summary below only counts "
         "what they show event by event. Times are UTC (ISO 8601).\n\n";
    if (lg.contains("apps"))
      s << "- **`" << lg["apps"]["file"].get<std::string>() << "`** (" << lg["apps"]["rows"].dump() << " rows): **the high-level log**, "
           "which application was used, when, and for how long. Columns: `app`, `source` (`recordings`: a session of calls, a gap of "
           "more than 30 minutes starting a new one; `sign-ins`: a sign-in, its duration unknown), `who` (the client that made the calls, "
           "or \"person N\" from the sign-ins: people are never named), `start`, `end`, `duration_s`, `events` (calls in the session). Use it "
           "for when and how long each tool is used: the busy days, the tools opened every day and those opened once a month, and which "
           "tools are used together in one sitting (they belong on the same screen of the new app).\n";
    if (lg.contains("calls"))
      s << "- **`" << lg["calls"]["file"].get<std::string>() << "`** (" << lg["calls"]["rows"].dump() << " rows): **the low-level log**, "
           "every call to every tool. Columns: `at`, `app`, `client`, `method`, `operation` (the path with ids templated as `{}`, so "
           "no record's id or value is in it), `status`, `duration_ms`, `process` (the program that made the call, when the kernel "
           "observer saw it). Use it for exactly which operations of each tool are used, how often, in what order, and how slow they "
           "are: every operation in it that the new app takes over must exist in the new app, and an operation never called is a "
           "feature the person doesn't need rebuilt.\n";
    s << "\n";
  }
  if (r["workflows"].empty()) {
    s << (r.contains("logs") ? "No workflow model was given, so the cases aren't summarised here: the activity logs above hold the "
                               "activity itself. Still, ask"
                             : "No recordings of the person's work were given, so no workflows were measured: ask")
      << " the person to walk you through a normal week in "
         "each tool before building its area, and write each step down as a checklist the app must support.\n\n";
  }
  for (const auto& w : r["workflows"]) {
    s << "### " << w["case"].get<std::string>() << " (" << w["cases"].dump() << " cases seen)\n\n";
    if (w.contains("variants")) {
      s << "The ways a case went, most common first (the app must support each):\n\n";
      for (const auto& v : w["variants"]) s << "- " << v["cases"].dump() << " case(s): " << join_list(v["steps"], " → ") << "\n";
    }
    if (w.contains("transitions") && !w["transitions"].empty()) {
      s << "\nTime between steps (median):\n\n";
      for (const auto& t : w["transitions"])
        s << "- " << t["from"].get<std::string>() << " → " << t["to"].get<std::string>() << ": " << t["median_seconds"].dump() << " s over " << t["cases"].dump() << " case(s)\n";
    }
    if (w.contains("value_flows") && !w["value_flows"].empty()) {
      s << "\nValues carried from one record into another (keep these links):\n\n";
      for (const auto& f : w["value_flows"]) s << "- " << f["from"].get<std::string>() << " → " << f["to"].get<std::string>() << " (" << f["cases"].dump() << " case(s))\n";
    }
    s << "\n";
  }

  std::string window;
  for (const auto& d : r["decisions"])
    if (window.empty() && d.contains("users") && d["users"].contains("active_means")) window = d["users"]["active_means"].get<std::string>();
  s << "## 9. Before planning ends: what this audit couldn't see\n\n"
    << "The needs in this brief are **not the limit** of what the person needs. Optum saw their tools through "
    << (window.empty() ? std::string("the records it was given") : "the records it was given (a person counted active if they " + window + ")")
    << ": charges, sign-ins and, where given, recordings of their work. Whatever fell outside that is missing here, and an application "
       "built only from this brief would miss it too. Before the planning phase is over, make sure you know all of the person's needs. "
       "Work through each point below with them, and add what you learn to the plan.\n\n"
    << "1. **Tools they use that Optum never saw.** Anything paid from another card or account, used for free, installed but signed into "
       "without the company's sign-in, or simply not used during the window. Ask them to list every tool they open in a normal month, "
       "and compare it with section 3. Don't assume section 3 is complete.\n"
    << "2. **Seasonal and cyclical work** that didn't happen inside the window: year-end accounts and tax filings, quarterly reports, "
       "annual renewals and contracts, payroll runs, a yearly event or sales season, audits, insurance. Walk through the person's year "
       "month by month and ask what they do that they haven't done lately. Each one is a need, and some bring a tool or a workflow of "
       "their own.\n"
    << "3. **Work done outside any tool:** spreadsheets on their own computer, email threads used as a to-do list, paper, notes on a "
       "phone. These are often the real system. Ask where each piece of work actually lives.\n"
    << "4. **Tools that are used but should go anyway.** A tool can be busy and still be the wrong tool: copying the same data between "
       "two places by hand, a workaround that takes longer than the work, paying for a large plan to use one feature. Point out each one "
       "you find, with what it costs them in time or money and what would replace it, and **let the person judge**. Phasing out a tool "
       "they rely on is their decision, never yours.\n"
    << "5. **Other people.** A contractor, an accountant or a client who logs in to one of these tools needs a way to keep working; that "
       "may keep a tool, or add access to the new app.\n"
    << "6. **Rules they must follow:** records they must keep for a number of years, data about their clients they must protect, "
       "anything their industry requires. These shape what the app stores and for how long.\n\n"
    << "### Questions to start with\n\n";
  for (const auto* d : decide) s << "- What is **" << (*d)["tool"].get<std::string>() << "** for, and should the app take over its job, connect to it, or drop it?\n";
  for (const auto& u : r["unknown"]) s << "- A charge or sign-in Optum couldn't name: " << (u.is_string() ? u.get<std::string>() : u.dump()) << ". What is it?\n";
  s << "- Is anyone else using these tools with them (a contractor, an accountant)? They'll need access to the new app or to stay on a kept tool.\n"
    << "- Where should the app run: on their own computer (one person, simplest), or on a small server or hosting account they own (if they "
       "need it from their phone or with others)?\n"
    << "- Which work happens rarely but matters (year-end, a yearly renewal, a tax filing)? Make sure the app handles it before cutover.\n\n";

  s << "## 10. The decision set, as data\n\n```json\n";
  ojson data = {{"title", r["title"]}, {"as_of", r["as_of"]}, {"currency", r["currency"]}, {"summary", r["summary"]},
                {"if_you_build", r["if_you_build"]}, {"decisions", r["decisions"]}, {"stages", r["stages"]}, {"renewals", r["renewals"]},
                {"workflows", r["workflows"]}};
  s << data.dump(1) << "\n```\n";
  return s.str();
}

}  // namespace optum
