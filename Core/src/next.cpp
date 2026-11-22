#include "optum/next.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>

#include "optum/ir.hpp"
#include "optum/proposal.hpp"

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

long long num(const ojson& j, const char* k) {
  const ojson& v = member(j, k);
  return v.is_number() ? v.get<long long>() : 0;
}

std::string join(const std::vector<std::string>& v, const std::string& sep) {
  std::string out;
  for (const auto& s : v) out += (out.empty() ? "" : sep) + s;
  return out;
}

std::string key_of(const ojson& f) { return str(f, "kind") + " | " + str(f, "subject"); }

const char* kNotRehearsed = "not rehearsed: replay the changed service on the recorded days before trusting it";

}  // namespace

ojson build_next_round(const NextInputs& in) {
  const ojson& m = in.model;
  if (!member(m, "components").is_array() || m["components"].empty())
    throw IrError("next: the model has no components (give optum model the code the company runs now, the services the "
                  "stages built included)");

  // Where each component sits: built by a stage, or the company's own code.
  std::map<std::string, std::string> built;  // component -> the stage that built it
  std::set<std::string> components;
  for (const auto& c : m["components"]) {
    components.insert(str(c, "id"));
    if (member(c, "built").is_string()) built[str(c, "id")] = str(c, "built");
  }
  auto where = [&](const std::string& component) -> std::string {
    if (const auto it = built.find(component); it != built.end()) return "built by " + it->second;
    if (components.count(component)) return "the company's own code";
    return "outside the analysed code";
  };

  ojson findings = ojson::array();
  auto add = [&](ojson f) { findings.push_back(std::move(f)); };

  // Reads on a schedule that outrun the changes there were to notice.
  for (const auto& r : member(m, "scheduled_reads")) {
    const long long calls = num(r, "calls"), writes = num(r, "writes_to_system");
    if (calls <= writes) continue;
    const std::string comp = str(r, "component");
    add({{"kind", "reads on a schedule"},
         {"subject", comp + " (" + str(r, "system") + ": " + str(r, "reads") + ")"},
         {"where", where(comp)},
         {"evidence", comp + " reads " + str(r, "system") + " (" + str(r, "reads") + ") every " + std::to_string(num(r, "every_seconds")) +
                          " s: " + std::to_string(num(r, "sweeps")) + " times, " + std::to_string(num(r, "calls_per_sweep")) +
                          (num(r, "calls_per_sweep") == 1 ? " call" : " calls") + " each" +
                          (member(r, "pages").is_boolean() && r["pages"].get<bool>() ? " (paging through the whole list)" : "") + ", " +
                          std::to_string(calls) + " calls in all, while " + str(r, "system") + " had " + std::to_string(writes) +
                          " writes in the window"},
         {"gain", "read only what changed since the last time, or start on the change itself: about " + std::to_string(writes) +
                      " calls' worth of work instead of " + std::to_string(calls)},
         {"basis", "observed (the recorded reads and writes)"},
         {"needs", "a 'changed since' filter on " + str(r, "system") + ", or an event when its records change"},
         {"status", kNotRehearsed}});
  }

  // Components that run but write nothing: someone reads what they find, or another component
  // took their work over and they were left running.
  std::map<std::string, std::set<std::string>> writers;  // system -> components writing it (recorded)
  for (const auto& c : m["components"])
    for (const auto& o : member(c, "operations"))
      if (str(o, "access") == "write" && num(o, "calls_seen") > 0) writers[str(o, "system")].insert(str(c, "id"));
  for (const auto& c : m["components"]) {
    if (num(c, "calls_seen") <= 0) continue;
    bool writes = false;
    std::set<std::string> reads;
    for (const auto& o : member(c, "operations")) {
      if (num(o, "calls_seen") <= 0) continue;
      if (str(o, "access") == "write") writes = true;
      else reads.insert(str(o, "system"));
    }
    if (writes) continue;
    const std::string id = str(c, "id");
    std::vector<std::string> others;
    for (const auto& sys : reads)
      for (const auto& w : writers[sys])
        if (w != id) others.push_back(w + " writes " + sys);
    add({{"kind", "runs, but writes nothing"},
         {"subject", id},
         {"where", where(id)},
         {"evidence", id + " made " + std::to_string(num(c, "calls_seen")) + " calls in the window, all reads (" +
                          join(std::vector<std::string>(reads.begin(), reads.end()), ", ") + ")" +
                          (others.empty() ? "" : "; " + join(others, ", "))},
         {"gain", "one service less to run, watch and keep, if nothing needs what it reads"},
         {"basis", "observed (the recorded calls)"},
         {"needs", "a person: does someone use what it reads (a report, an answer to a caller), or did another component take "
                   "its work over, leaving it running?"},
         {"status", "a question first"}});
  }

  // Code that still reaches a system a stage retired.
  std::map<std::string, std::string> retired;  // system -> since
  for (const auto& r : member(member(member(m, "simplicity"), "services_paid_for"), "retired"))
    retired[str(r, "system")] = str(r, "since");
  for (const auto& c : m["components"]) {
    for (const auto& o : member(c, "operations")) {
      const auto it = retired.find(str(o, "system"));
      if (it == retired.end()) continue;
      const std::string id = str(c, "id");
      const bool calls = num(o, "calls_seen") > 0;
      add({{"kind", calls ? "still calls a retired system" : "code for a retired system"},
           {"subject", id + " (" + str(o, "system") + ": " + str(o, "operation") + ")"},
           {"where", where(id)},
           {"evidence", id + "'s code " + (calls ? "calls " : "still holds a call to ") + str(o, "system") + " (" + str(o, "operation") +
                            "), retired since " + it->second + (calls ? ": " + std::to_string(num(o, "calls_seen")) + " calls in the window" : "")},
           {"gain", "less code to keep; nothing can reach a retired tool by mistake"},
           {"basis", calls ? "observed (the recorded calls)" : "static (the code)"},
           {"needs", "if it's the fallback's write-through, remove it once the fallback window has closed"},
           {"status", "a question first"}});
    }
  }

  // Paid services: unused, or barely used.
  for (const auto& p : member(member(member(m, "simplicity"), "services_paid_for"), "paid_but_unused"))
    add({{"kind", "a paid service nothing uses"},
         {"subject", str(p, "system")},
         {"where", "a paid service"},
         {"evidence", str(p, "system") + ": " + str(p, "why")},
         {"gain", "its subscription"},
         {"basis", "observed (no recorded calls), declared (the subscription)"},
         {"needs", "a person: is it used outside the recording proxy?"},
         {"status", "a question first"}});
  for (const auto& s : member(member(m, "usage"), "services")) {
    const ojson& k = member(s, "kinds_of_record");
    if (!member(k, "share").is_number() || k["share"].get<double>() >= 20.0) continue;
    add({{"kind", "a paid service barely used"},
         {"subject", str(s, "system")},
         {"where", "a paid service"},
         {"evidence", str(s, "system") + ": " + member(k, "used").dump() + " of the " + member(k, "offered").dump() +
                          " kinds of record it offers are used (" + member(k, "share").dump() + "%)"},
         {"gain", "what it costs, against owning the small part that's used (optum cost)"},
         {"basis", "measured (observed use, the published description)"},
         {"needs", "a stage that moves the used part in house"},
         {"status", "a candidate for a stage"}});
  }

  // The optimizations: from plans made on this window, and the model's duplicated work.
  for (auto o : find_optimizations(in.plans, m)) {
    std::string w = "the company's own code";
    const std::string svc = str(o, "service");
    if (svc.rfind("service for ", 0) == 0) {
      w = where(svc.substr(12));
    } else if (member(o, "service").is_null()) {  // the same work done more than once: where each of them is
      std::set<std::string> ws;
      const std::string subj = str(o, "subject");
      for (std::size_t at = 0; at <= subj.size();) {
        const std::size_t end = std::min(subj.find(" and ", at), subj.size());
        ws.insert(where(subj.substr(at, end - at)));
        at = end + 5;
      }
      w = join(std::vector<std::string>(ws.begin(), ws.end()), "; ");
    }
    ojson f = {{"kind", o["kind"]}, {"subject", o["subject"]}, {"where", w}};
    for (const char* k : {"evidence", "gain", "basis", "needs", "status"}) f[k] = o[k];
    add(f);
  }

  // The round: against the last one.
  std::set<std::string> before;
  if (in.previous) {
    const ojson& prev = *in.previous;
    for (const auto& f : member(prev, "findings")) before.insert(key_of(f));
    for (const auto& f : member(prev, "optimizations")) before.insert(key_of(f));
  }
  std::set<std::string> now;
  std::map<std::string, long long> by_where, by_round;
  for (auto& f : findings) {
    const std::string k = key_of(f);
    now.insert(k);
    f["round"] = !in.previous ? "first round" : before.count(k) ? "still there" : "new since the last round";
    ++by_where[str(f, "where")];
    ++by_round[str(f, "round")];
  }
  ojson gone = ojson::array();
  if (in.previous) {
    auto add_gone = [&](const ojson& f) {
      if (!now.count(key_of(f))) gone.push_back({{"kind", f["kind"]}, {"subject", f["subject"]}});
    };
    for (const auto& f : member(*in.previous, "findings")) add_gone(f);
    for (const auto& f : member(*in.previous, "optimizations")) add_gone(f);
  }

  // What was learnt this round, and what wasn't.
  ojson learnt = {{"components", static_cast<long long>(components.size())}, {"built_by_a_stage", ojson::array()}, {"not_learnt", ojson::array()}};
  for (const auto& [id, by] : built) learnt["built_by_a_stage"].push_back({{"component", id}, {"built", by}});
  std::map<std::string, std::pair<std::string, long long>> outside;  // client -> who, calls
  for (const auto& o : member(m, "outside_the_code")) {
    auto& e = outside[str(o, "client")];
    e.first = str(o, "who");
    e.second += num(o, "calls");
  }
  for (const auto& [client, e] : outside)
    learnt["not_learnt"].push_back({{"client", client},
                                    {"who", e.first.empty() ? ojson("not declared: give its code, or declare it as an actor") : ojson(e.first)},
                                    {"calls", e.second}});

  ojson summary = {{"findings", findings.size()}, {"by_where", by_where}, {"by_round", by_round}, {"gone", gone.size()}};
  return {{"next_version", "0.1"},
          {"label", in.label},
          {"window", member(m, "window")},
          {"rules", "every finding is copied from the model or from the optimizations over the plans; 'where' is where it "
                    "is (a service a stage built, as the deployment's \"built\" declares; the company's own code; a paid "
                    "service); 'round' compares with the last round by kind and subject. A finding gone may have been "
                    "removed, or not seen in this window: check the window before counting it."},
          {"learnt", learnt},
          {"findings", findings},
          {"gone", gone},
          {"summary", summary}};
}

std::string next_round_markdown(const ojson& r) {
  std::ostringstream md;
  md << "# The next round: " << r["label"].get<std::string>() << "\n\n";
  const ojson& w = r["window"];
  if (w.is_array() && w.size() == 2 && w[0].is_string()) md << "Window: " << w[0].get<std::string>() << " to " << w[1].get<std::string>() << ".\n\n";
  md << r["rules"].get<std::string>() << "\n\n## Learnt\n\n" << r["learnt"]["components"] << " components";
  if (!r["learnt"]["built_by_a_stage"].empty()) {
    md << ", of them built by a stage:\n\n";
    for (const auto& b : r["learnt"]["built_by_a_stage"])
      md << "- " << b["component"].get<std::string>() << " (" << b["built"].get<std::string>() << ")\n";
  } else {
    md << ".\n";
  }
  if (!r["learnt"]["not_learnt"].empty()) {
    md << "\nTraffic not learnt as code:\n\n";
    for (const auto& n : r["learnt"]["not_learnt"])
      md << "- " << n["client"].get<std::string>() << ": " << n["calls"] << " calls (" << n["who"].get<std::string>() << ")\n";
  }
  md << "\n## Findings (" << r["findings"].size() << ")\n";
  if (r["findings"].empty()) md << "\nNone in this window.\n";
  for (const auto& f : r["findings"]) {
    md << "\n### " << f["kind"].get<std::string>() << ": " << f["subject"].get<std::string>() << "\n\n"
       << "- **Where:** " << f["where"].get<std::string>() << ". **Round:** " << f["round"].get<std::string>() << "\n"
       << "- **Evidence:** " << f["evidence"].get<std::string>() << " (" << f["basis"].get<std::string>() << ")\n"
       << "- **Gain:** " << f["gain"].get<std::string>() << "\n"
       << "- **Needs:** " << f["needs"].get<std::string>() << "\n"
       << "- **Status:** " << f["status"].get<std::string>() << "\n";
  }
  if (!r["gone"].empty()) {
    md << "\n## Gone since the last round\n\n";
    for (const auto& g : r["gone"]) md << "- " << g["kind"].get<std::string>() << ": " << g["subject"].get<std::string>() << "\n";
  }
  return md.str();
}

}  // namespace optum
