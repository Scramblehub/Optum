// optum access-plan: the access Optum asks for, per phase (access_plan.hpp).
#include "optum/access_plan.hpp"

#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "optum/infer.hpp"
#include "optum/ir.hpp"

namespace optum {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using ojson = nlohmann::ordered_json;

json read_json(const fs::path& p) {
  std::ifstream f(p);
  if (!f) throw IrError(p.string() + ": cannot open");
  json j = json::parse(f, nullptr, false);
  if (j.is_discarded()) throw IrError(p.string() + ": not JSON");
  return j;
}

// Which system runs a target ("n8n:orders" under "automation" when runs.automation holds "n8n:*").
std::string runner_of(const json& dep, const std::string& target) {
  if (!dep.contains("runs") || !dep["runs"].is_object()) return "";
  std::string best;
  std::size_t best_len = 0;
  for (const auto& [sys, pats] : dep["runs"].items())
    for (const auto& p : pats) {
      if (!p.is_string()) continue;
      const std::string pat = p.get<std::string>();
      const bool star = !pat.empty() && pat.back() == '*';
      const std::string stem = star ? pat.substr(0, pat.size() - 1) : pat;
      const bool hit = star ? target.rfind(stem, 0) == 0 : target == pat;
      if (hit && stem.size() >= best_len) best = sys, best_len = stem.size();
    }
  return best;
}

// At most n bytes, never cutting a UTF-8 character.
std::string cut(const std::string& s, std::size_t n) {
  if (s.size() <= n) return s;
  while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
  return s.substr(0, n) + "...";
}

}  // namespace

ojson access_plan(const AccessPlanInputs& in) {
  const json& dep = in.deployment;
  if (!dep.is_object() || !dep.contains("systems") || !dep["systems"].is_object()) throw IrError("access-plan: the deployment has no \"systems\"");
  const json systems = dep["systems"];
  std::vector<std::string> live;
  for (const auto& [name, sys] : systems.items())
    if (!sys.contains("retired")) live.push_back(name);

  ojson phases = ojson::array();
  auto phase = [&](int n, const char* name, const char* identity, const char* lasts, ojson grants, ojson notes = ojson::array()) {
    phases.push_back({{"phase", n}, {"name", name}, {"identity", identity}, {"lasts", lasts}, {"grants", grants}, {"notes", notes}});
  };

  // 1. Read: the code and exports the deployment says run where.
  {
    ojson g = ojson::array();
    if (dep.contains("runs") && dep["runs"].is_object())
      for (const auto& [sys, pats] : dep["runs"].items()) {
        if (systems.contains(sys) && systems[sys].contains("retired")) continue;
        for (const auto& p : pats)
          g.push_back({{"what", p.get<std::string>().rfind("n8n:", 0) == 0 ? "the flows' export" : "the code's repository"}, {"of", p},
                       {"on", sys}, {"access", "read"}, {"evidence", "deployment: runs." + sys}});
      }
    phase(1, "read", "optum-reader", "the engagement", g);
  }
  // 2. Observe: a place on the path to each system in scope, within its terms.
  std::vector<std::string> withheld;
  {
    ojson g = ojson::array(), notes = ojson::array();
    for (const auto& name : live) {
      const std::string t = terms_for(dep, name, "observe");
      if (t != "allowed") {  // fail closed: only terms read and allowing it grant a place to observe it
        withheld.push_back(name);
        notes.push_back(t == "not recorded" ? "left out: " + name + " (no terms recorded: read them, record them, then it can be observed; optum terms)"
                                            : "left out: " + name + " (its terms don't allow observing it)");
        continue;
      }
      g.push_back({{"system", name}, {"hosts", systems[name].value("hosts", json::array())}, {"access", "a place on the network path"},
                   {"credentials", "none of its own"}, {"evidence", "deployment: systems." + name + ".hosts"}});
    }
    notes.push_back("set up by the company's operations team (a sidecar, gateway logs or HAR exports); recordings pseudonymised at capture");
    phase(2, "observe", "optum-recorder", "weeks, then switched off", g, notes);
  }
  phase(3, "analyse", "optum-analyst", "the engagement", ojson::array(), ojson::array({"no network access at all: the read-only copies and recordings only"}));

  // The stage: each service's plan and answers.
  struct Svc {
    std::string dir, target, name;
    json plan, answers;
  };
  std::vector<Svc> svcs;
  for (const auto& d : in.services) {
    Svc s{d.string(), "", "", read_json(d / "plan.json"), fs::exists(d / "answers.json") ? read_json(d / "answers.json") : json::object()};
    s.target = s.plan.value("target", "");
    s.name = s.answers.value("service", fs::path(d).filename().string());
    svcs.push_back(std::move(s));
  }
  std::set<std::string> touched;
  for (const auto& s : svcs) {
    for (const auto& st : s.plan.value("steps", json::array())) touched.insert(st.value("system", ""));
    if (s.answers.contains("case_read")) touched.insert(s.answers["case_read"].value("system", ""));
  }
  touched.erase("");
  // 4. Rehearse.
  {
    ojson g = ojson::array();
    for (const auto& t : touched)
      g.push_back({{"system", t}, {"where", "a staging copy or what-if mirror, pseudonymised"}, {"access", "read and write, there only"},
                   {"evidence", "the stage's plans touch it"}});
    phase(4, "rehearse", "optum-rehearse", "per rehearsal", g, ojson::array({"never production; the company's code runs under a tracer only here"}));
  }
  // 5. Change: this stage's switch points.
  {
    ojson g = ojson::array(), notes = ojson::array();
    for (const auto& s : svcs) {
      const std::string runner = runner_of(dep, s.target);
      bool regulated = false;
      for (const auto& st : s.plan.value("steps", json::array())) {
        if (st.value("access", "") != "write") continue;
        const std::string sys = st.value("system", "");
        const std::string op = st.value("operation", "");
        if (systems.contains(sys) && systems[sys].contains("regulated"))
          for (const auto& r : systems[sys]["regulated"])
            if (r.is_string() && op.find(r.get<std::string>()) != std::string::npos) regulated = true;
      }
      g.push_back({{"switch", s.target}, {"on", runner.empty() ? ojson(nullptr) : ojson(runner)},
                   {"access", "write: its trigger (webhook target, flow on or off, routing), through the company's deployment pipeline"},
                   {"approvals", regulated ? 2 : 1}, {"evidence", "plan " + s.dir + " (target " + s.target + ")"}});
      if (runner.empty()) notes.push_back(s.target + ": the deployment doesn't say what runs it: name it in \"runs\" before the switch");
      if (regulated) notes.push_back(s.target + ": writes a regulated record: two people approve each action");
    }
    notes.push_back("each action needs a recorded approval (optum audit approve); falling back needs none; revoked after the window");
    phase(5, "change", "optum-operator", "the switch window, then revoked", g, notes);
  }
  // 6. Run: per service, per kept system, the operations its plan uses.
  {
    ojson g = ojson::array();
    for (const auto& s : svcs) {
      std::map<std::string, std::map<std::string, std::string>> ops;  // system -> operation -> access
      std::map<std::string, std::string> why;
      if (s.answers.contains("case_read")) {
        const json& cr = s.answers["case_read"];
        ops[cr.value("system", "")]["GET " + cr.value("path", "")] = "read";
        why[cr.value("system", "")] = "answers: case_read";
      }
      // The answers' lookups (a read) and creates (a write) on a kept system.
      const json given = s.answers.value("answers", json::object());  // kept: items() is a view of it
      for (const auto& [about, an] : given.items()) {
        if (!an.is_object()) continue;
        for (const char* kind : {"lookup", "create"}) {
          if (!an.contains(kind) || !an[kind].is_object()) continue;
          const json& x = an[kind];
          const std::string sys = x.value("system", "");
          if (sys.empty()) continue;
          const bool lookup = std::string(kind) == "lookup";
          const std::string op = x.contains("model") ? "rpc " + x.value("model", "") + (lookup ? ".search" : ".create")
                                                     : std::string(lookup ? "GET " : "POST ") + x.value("path", "?");
          auto& a = ops[sys][op];
          if (a != "write") a = lookup ? "read" : "write";
          why[sys] = (why.count(sys) ? why[sys] + ", " : "") + "answers: " + kind + " (" + cut(about, 40) + ")";
        }
      }
      for (const auto& st : s.plan.value("steps", json::array())) {
        const std::string sys = st.value("system", "");
        auto& a = ops[sys][st.value("operation", "")];
        if (a != "write") a = st.value("access", "read");
        why[sys] = why.count(sys) ? why[sys] + ", plan step " + std::to_string(st.value("n", 0)) : "plan step " + std::to_string(st.value("n", 0));
      }
      for (const auto& [sys, list] : ops) {
        if (sys.empty()) continue;
        ojson o = ojson::array();
        for (const auto& [op, acc] : list) o.push_back({{"operation", op}, {"access", acc}});
        g.push_back({{"service", s.name}, {"account", s.name + "@" + sys}, {"system", sys}, {"operations", o}, {"evidence", why[sys]}});
      }
    }
    phase(6, "run", "each service's own account", "ongoing, the company's", g,
          ojson::array({"exactly these operations: optum gate's contracts check holds the code to them"}));
  }
  // 7. Fix.
  {
    ojson g = ojson::array();
    if (dep.contains("runs") && dep["runs"].is_object())
      for (const auto& [sys, pats] : dep["runs"].items())
        for (const auto& p : pats)
          if (p.get<std::string>().rfind("n8n:", 0) != 0 && !(systems.contains(sys) && systems[sys].contains("retired")))
            g.push_back({{"repository", p}, {"access", "open pull requests; never push"}, {"evidence", "deployment: runs." + sys}});
    phase(7, "fix", "optum-fixer", "per fix", g, ojson::array({"the company's review and CI decide"}));
  }

  ojson out = ojson::object();
  out["stage"] = in.stage;
  out["status"] = "proposed: the company's security team reviews, changes and applies it in their own tools; Optum creates no identity";
  out["phases"] = phases;
  out["withheld"] = withheld;
  out["principles"] = ojson::array({"one identity per job", "access grows by phase and shrinks when it's done", "people approve every change to production",
                                    "everything logged where Optum can't edit it"});
  return out;
}

std::string access_plan_markdown(const ojson& p) {
  std::ostringstream s;
  s << "# Access plan" << (p["stage"].get<std::string>().empty() ? "" : ": " + p["stage"].get<std::string>()) << "\n\n**"
    << p["status"].get<std::string>() << ".**\n";
  for (const auto& ph : p["phases"]) {
    s << "\n## " << ph["phase"].dump() << ". " << ph["name"].get<std::string>() << ": `" << ph["identity"].get<std::string>() << "` ("
      << ph["lasts"].get<std::string>() << ")\n\n";
    for (const auto& g : ph["grants"]) {
      s << "- ";
      bool first = true;
      for (const auto& [k, v] : g.items()) {
        if (k == "evidence") continue;
        s << (first ? "" : "; ") << k << ": " << (v.is_string() ? v.get<std::string>() : v.dump());
        first = false;
      }
      s << " *(" << g["evidence"].get<std::string>() << ")*\n";
    }
    if (ph["grants"].empty()) s << "- nothing\n";
    for (const auto& n : ph["notes"]) s << "\n> " << n.get<std::string>() << "\n";
  }
  return s.str();
}

}  // namespace optum
