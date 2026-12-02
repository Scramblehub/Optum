#include "optum/scorecard.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <sstream>

#include "optum/ir.hpp"

namespace optum {
namespace {

using ojson = nlohmann::ordered_json;

const ojson& member(const ojson& j, const char* k) {
  static const ojson null_value;
  return j.is_object() && j.contains(k) ? j[k] : null_value;
}

std::string str(const ojson& j, const char* k) {
  const ojson& v = member(j, k);
  return v.is_string() ? v.get<std::string>() : std::string();
}

struct Card {
  ojson metrics = ojson::array();
  void add(const std::string& group, const std::string& name, const ojson& value, const std::string& unit, const char* better,
           const std::string& basis, const std::string& source) {
    if (value.is_null()) return;
    metrics.push_back({{"group", group}, {"name", name}, {"value", value}, {"unit", unit},
                       {"better", better ? ojson(better) : ojson(nullptr)}, {"basis", basis}, {"source", source}});
  }
};

// Which way is better for the model's simplicity figures: fewer of everything.
const char* simplicity_better(const std::string&) { return "lower"; }

std::string evidence_basis(const ojson& f) {
  std::string out;
  for (const auto& e : member(f, "evidence"))
    if (e.is_string()) out += (out.empty() ? "" : ", ") + e.get<std::string>();
  return out.empty() ? "measured" : "measured (" + out + ")";
}

}  // namespace

ojson build_scorecard(const ScorecardInputs& in) {
  if (!in.model && !in.link && !in.cost && in.replays.empty() && !in.proposal && in.scores.empty())
    throw IrError("scorecard: give it at least one report (--model, --link, --cost, --replay, --proposal, --score)");
  Card c;
  ojson inputs = ojson::array();

  if (in.model) {
    const ojson& m = *in.model;
    inputs.push_back("optum model");
    // Simplicity: the figures as the model reports them.
    for (const auto& f : member(member(m, "simplicity"), "figures"))
      c.add("simplicity", str(f, "name"), member(f, "value"), str(f, "unit"), simplicity_better(str(f, "name")), evidence_basis(f),
            "optum model (simplicity)");
    // Service usage: each paid service's share, and how many use under a fifth of what they offer.
    const ojson& usage = member(m, "usage");
    long long low = 0, measured = 0;
    for (const auto& s : member(usage, "services")) {
      const ojson& k = member(s, "kinds_of_record");
      c.add("service usage", str(s, "system") + ": kinds of record used", member(k, "share"), "% of offered", nullptr,
            "measured (observed, published description)", "optum model --contracts");
      ++measured;
      if (member(k, "share").is_number() && k["share"].get<double>() < 20.0) ++low;
    }
    if (measured) {
      c.add("service usage", "services using under 20% of what they offer", low, "services", "lower",
            "measured (observed, published description)", "optum model --contracts");
      c.add("service usage", "paid services without a published description", ojson(member(usage, "without_a_description").size()),
            "services", "lower", "declared", "optum model --contracts");
    }
    // What could go: components by class, and the same work done more than once.
    std::map<std::string, long long> classes;
    for (const auto& comp : member(m, "components")) ++classes[str(member(comp, "replaceability"), "class")];
    for (const char* cls : {"independently_removable", "replaceable_after_dependents_change", "essential", "unknown"})
      c.add("what could go", std::string("components: ") + cls, classes.count(cls) ? classes[cls] : 0, "components", nullptr,
            "measured (static, observed, declared)", "optum model");
    long long dup_caps = 0;
    for (const auto& cap : member(m, "capabilities")) {
      std::map<std::vector<std::string>, int> by_cover;
      for (const auto& i : member(cap, "implementations")) {
        std::vector<std::string> cover;
        for (const auto& x : member(i, "covers"))
          if (x.is_string()) cover.push_back(x.get<std::string>());
        std::sort(cover.begin(), cover.end());
        if (!cover.empty()) ++by_cover[cover];
      }
      for (const auto& [cover, n] : by_cover) {
        const bool only_reads = std::all_of(cover.begin(), cover.end(), [](const std::string& x) { return x.rfind("reads ", 0) == 0; });
        if (n > 1 && !only_reads) ++dup_caps;  // the same rule as the proposal's: reading the same system isn't the same work
      }
    }
    c.add("what could go", "capabilities done more than once", dup_caps, "capabilities", "lower", "measured (observed, static)", "optum model");
    const ojson& wf = member(m, "workflows");
    c.add("workflows", "cases followed", member(wf, "cases"), str(wf, "case"), nullptr, "measured (observed)", "optum model");
    c.add("workflows", "writes not linked to a case", member(wf, "writes_not_linked"), "writes", "lower", "measured (observed)", "optum model");
    if (m.contains("case_kinds") && m["case_kinds"].is_array())
      c.add("workflows", "kinds of case followed", static_cast<long long>(m["case_kinds"].size()), "kinds", nullptr, "measured (observed)", "optum model");
  }

  if (in.link) {
    const ojson& l = *in.link;
    inputs.push_back("optum link");
    const ojson& p = member(l, "places");
    c.add("people", "people", member(p, "people"), "people", nullptr, "measured (holdings)", "optum link");
    c.add("people", "most places one person is kept", member(p, "max"), "systems", "lower", "measured (holdings)", "optum link");
    c.add("people", "median places a person is kept", member(p, "median"), "systems", "lower", "measured (holdings)", "optum link");
    c.add("people", "people kept in more than one place", member(p, "in_more_than_one"), "people", "lower", "measured (holdings)", "optum link");
    const ojson& counts = member(l, "counts");
    c.add("people", "conflicts held back", member(counts, "conflicts"), "conflicts", nullptr, "measured", "optum link");
    const ojson& s = member(l, "score");
    c.add("people", "link precision", member(s, "precision"), "share", "higher", "scored against a ground truth", "optum link --truth");
    c.add("people", "link recall", member(s, "recall"), "share", "higher", "scored against a ground truth", "optum link --truth");
  }

  if (in.cost) {
    const ojson& k = *in.cost;
    inputs.push_back("optum cost");
    const std::string firm = str(k, "firmness");
    const std::string basis = firm.substr(0, firm.find(':'));
    const ojson& m = member(k, "monthly");
    c.add("cost", "owning, a month", member(m, "owning"), str(k, "currency"), "lower", basis, "optum cost");
    c.add("cost", "the SaaS today, a month", member(m, "saas"), str(k, "currency"), nullptr, basis, "optum cost");
    c.add("cost", "saving, a month", member(m, "saving"), str(k, "currency"), "higher", basis, "optum cost");
    c.add("cost", "break-even", member(k, "break_even_months"), "months", "lower", basis, "optum cost");
  }

  for (const auto& r : in.replays) {
    inputs.push_back("optum replay: " + str(r, "target"));
    const ojson& s = member(r, "summary");
    const double cases = member(s, "cases").is_number() ? s["cases"].get<double>() : 0;
    const double eq = member(s, "equivalent").is_number() ? s["equivalent"].get<double>() : 0;
    c.add("agreement", str(r, "target") + ": cases agreeing", cases > 0 ? ojson(std::round(1000.0 * eq / cases) / 10.0) : ojson(nullptr), "%",
          "higher", "replayed", "optum replay");
    c.add("agreement", str(r, "target") + ": coverage", member(s, "coverage"), "%", "higher", "replayed", "optum replay");
  }

  if (in.proposal) {
    const ojson& p = *in.proposal;
    inputs.push_back("optum proposal: " + str(p, "stage"));
    long long refs = 0, unrehearsed = 0;
    for (const auto& d : member(p, "deltas"))
      if (str(d, "kind") == "copy becomes a reference") ++refs;
    for (const auto& o : member(p, "optimizations"))
      if (str(o, "status").rfind("not rehearsed", 0) == 0) ++unrehearsed;
    c.add("proposal", "copies that could be references", refs, "records", nullptr, "measured (the plans' value sources)", "optum proposal");
    c.add("proposal", "optimizations found", ojson(member(p, "optimizations").size()), "optimizations", nullptr, "observed", "optum proposal");
    c.add("proposal", "optimizations not yet rehearsed", unrehearsed, "optimizations", "lower", "observed", "optum proposal");
    c.add("proposal", "warnings", ojson(member(p, "warnings").size()), "warnings", "lower", "observed", "optum proposal");
    for (const auto& n : member(p, "numbers"))
      c.add("proposal", str(n, "figure") + " (proposed)", member(n, "proposed"), str(n, "unit"), nullptr, str(n, "basis"), "optum proposal");
  }

  for (const auto& [name, s] : in.scores) {
    inputs.push_back("optum score: " + name);
    c.add("accuracy", name + ": edge precision", member(member(s, "edges"), "precision"), "share", "higher", "scored against a hand-checked graph",
          "optum score");
    c.add("accuracy", name + ": edge recall", member(member(s, "edges"), "recall"), "share", "higher", "scored against a hand-checked graph",
          "optum score");
  }

  // The change since the last scorecard that had each metric.
  for (auto& mtr : c.metrics) {
    mtr["previous"] = nullptr;
    mtr["change"] = nullptr;
    mtr["trend"] = nullptr;
    for (auto h = in.history.rbegin(); h != in.history.rend(); ++h) {
      const ojson* found = nullptr;
      for (const auto& old : member(*h, "metrics"))
        if (old["group"] == mtr["group"] && old["name"] == mtr["name"]) found = &old;
      if (!found) continue;
      const ojson& prev = (*found)["value"];
      mtr["previous"] = prev;
      if (prev.is_number() && mtr["value"].is_number()) {
        const double d = mtr["value"].get<double>() - prev.get<double>();
        mtr["change"] = std::round(d * 100.0) / 100.0;
        const std::string better = mtr["better"].is_string() ? mtr["better"].get<std::string>() : "";
        mtr["trend"] = d == 0 ? "same" : better.empty() ? "changed" : ((d < 0) == (better == "lower") ? "better" : "worse");
      }
      break;
    }
  }
  ojson groups = ojson::array();
  std::set<std::string> seen;
  for (const auto& mtr : c.metrics)
    if (seen.insert(mtr["group"].get<std::string>()).second) groups.push_back(mtr["group"]);
  return {{"scorecard_version", "0.1"},
          {"label", in.label},
          {"rules", "every value is copied from the report named as its source, with that report's basis; nothing is "
                    "computed anew. 'better' says which way is better where that is plain; the trend compares with the "
                    "last scorecard in the history that had the same metric."},
          {"inputs", inputs},
          {"groups", groups},
          {"metrics", c.metrics}};
}

std::string scorecard_markdown(const ojson& card) {
  std::ostringstream md;
  md << "# Scorecard: " << card["label"].get<std::string>() << "\n\n" << card["rules"].get<std::string>() << "\n";
  for (const auto& g : card["groups"]) {
    md << "\n## " << g.get<std::string>() << "\n\n| Metric | Value | Since last | Basis |\n|---|---|---|---|\n";
    for (const auto& m : card["metrics"]) {
      if (m["group"] != g) continue;
      std::string since = "first";
      if (!m["previous"].is_null()) {
        since = m["previous"].dump() + " → " + m["value"].dump();
        if (m["trend"].is_string() && m["trend"] != "same") since += " (" + m["trend"].get<std::string>() + ")";
        else if (m["trend"] == "same") since = "same";
      }
      md << "| " << m["name"].get<std::string>() << " | " << m["value"].dump() << " " << m["unit"].get<std::string>() << " | " << since
         << " | " << m["basis"].get<std::string>() << " |\n";
    }
  }
  return md.str();
}

}  // namespace optum
