#include "optum/proposal.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>
#include <sstream>

#include "optum/infer.hpp"
#include "optum/ir.hpp"
#include "optum/simplicity.hpp"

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

std::string join(const std::vector<std::string>& xs, const char* sep = ", ") {
  std::string out;
  for (const auto& x : xs) out += (out.empty() ? "" : sep) + x;
  return out;
}

// A plan's targets: one component id, or several ("a+b"), or a capability's implementations.
std::vector<std::string> plan_targets(const ojson& plan) {
  std::vector<std::string> out;
  const ojson& t = member(plan, "targets");
  if (t.is_array()) {
    for (const auto& x : t)
      if (x.is_string()) out.push_back(x.get<std::string>());
  }
  if (out.empty()) {
    std::string s = str(plan, "target");
    std::size_t start = 0;
    while (start <= s.size() && !s.empty()) {
      const auto end = std::min(s.find('+', start), s.size());
      if (end > start) out.push_back(s.substr(start, end - start));
      start = end + 1;
    }
  }
  return out;
}

// A number side by side, with its basis and where it came from.
ojson number(const std::string& figure, const std::string& unit, const ojson& today, const ojson& proposed,
             const std::string& basis, const std::string& source) {
  ojson n = {{"figure", figure}, {"unit", unit}, {"today", today}, {"proposed", proposed}};
  if (today.is_number_integer() && proposed.is_number_integer()) {
    n["change"] = proposed.get<long long>() - today.get<long long>();
  } else if (today.is_number() && proposed.is_number()) {
    const double c = proposed.get<double>() - today.get<double>();
    n["change"] = std::round(c * 100.0) / 100.0;
  } else {
    n["change"] = nullptr;
  }
  n["basis"] = basis;
  n["source"] = source;
  return n;
}

// The firmness word of a cost case: "measured", "estimate", "assumption" or "illustrative".
std::string cost_basis(const ojson& cost) {
  const std::string f = str(cost, "firmness");
  const auto colon = f.find(':');
  return colon == std::string::npos ? (f.empty() ? "assumption" : f) : f.substr(0, colon);
}

// Which systems hold the same people: for each pair of systems, the people both keep (from optum
// link's clusters, as far as identity shows).
ojson shared_people(const ojson& link) {
  std::map<std::pair<std::string, std::string>, long long> pairs;
  for (const auto& c : member(link, "clusters")) {
    std::set<std::string> tools;
    for (const auto& r : member(c, "records")) tools.insert(str(r, "tool"));
    for (auto a = tools.begin(); a != tools.end(); ++a)
      for (auto b = std::next(a); b != tools.end(); ++b) ++pairs[{*a, *b}];
  }
  std::vector<std::pair<long long, std::pair<std::string, std::string>>> sorted;
  for (const auto& [k, n] : pairs) sorted.push_back({n, k});
  std::sort(sorted.begin(), sorted.end(), [](const auto& x, const auto& y) { return x.first != y.first ? x.first > y.first : x.second < y.second; });
  ojson out = ojson::array();
  for (const auto& [n, k] : sorted) out.push_back({{"systems", {k.first, k.second}}, {"people", n}});
  return out;
}

}  // namespace

// A capability's cover made only of reads ("reads shop"): two components reading the same system
// aren't doing the same work, so it never makes a duplicate.
static bool only_reads(const std::vector<std::string>& cover) {
  return std::all_of(cover.begin(), cover.end(), [](const std::string& c) { return c.rfind("reads ", 0) == 0; });
}

ojson find_optimizations(const std::vector<ojson>& plans, const ojson& model) {
  ojson optimizations = ojson::array();
  // ----------------------------------------------------------------------------- optimizations
  // Changes beyond like-for-like, each with its evidence. None is in the proposed layout above:
  // like-for-like stays the default, and an optimization is a choice, trusted only once a replay of
  // the changed service agrees (status says which).
  const char* not_rehearsed = "not rehearsed: replay the changed service on the recorded days before trusting it";
  for (const auto& p : plans) {
    const std::string svc = "service for " + str(p, "target");
    const ojson& trig = member(p, "trigger");
    // Poll -> event: the old component found its work by reading on a schedule.
    const ojson& poll = member(trig, "observed_poll");
    if (poll.is_object()) {
      optimizations.push_back(
          {{"kind", "start on the event, not a poll"},
           {"service", svc},
           {"subject", svc},
           {"evidence", "the old component polled " + str(poll, "system") + " (" + str(poll, "operation") + ", " +
                            member(poll, "reads").dump() + " reads, a median " + member(poll, "median_gap_seconds").dump() +
                            " s apart in the recordings): each case waits up to a poll's interval before anything happens"},
           {"gain", "each case handled when it arrives instead of at the next poll; the polling reads go"},
           {"basis", "observed (the recorded poll)"},
           {"needs", "an event when the record is made (a webhook, or the new service receiving it directly)"},
           {"status", not_rehearsed}});
    } else if (member(trig, "suggestion").is_string()) {
      optimizations.push_back({{"kind", "start on the event, not a schedule"},
                               {"service", svc},
                               {"subject", svc},
                               {"evidence", str(trig, "suggestion") + " (it followed that event in " + member(trig, "follows_in").dump() + " cases)"},
                               {"gain", "each case handled as soon as the event happens"},
                               {"basis", "observed (the recorded order of events)"},
                               {"needs", "nothing new: the event already exists"},
                               {"status", not_rehearsed}});
    }
    // Which earlier steps later steps rely on: a lookup of their result, or a branch on them.
    std::set<long long> relied_on;
    for (const auto& s : p["steps"]) {
      if (member(s, "only_if").is_object() && member(s["only_if"], "step").is_number_integer())
        relied_on.insert(s["only_if"]["step"].get<long long>());
      for (const auto& f : member(s, "fields")) {
        const std::string from = str(member(f, "source"), "from");
        if (from.rfind("step", 0) == 0) {
          std::size_t i = 4;
          long long n = 0;
          while (i < from.size() && std::isdigit(static_cast<unsigned char>(from[i]))) n = n * 10 + (from[i++] - '0');
          if (i > 4) relied_on.insert(n);
        }
      }
    }
    const auto& steps = p["steps"];
    // A guard: a read carrying the same natural key as a later write on the same system (the
    // invoice counted by "order {id}" before one is created with that ref): the check that makes the
    // write once per case, as optum generate treats it. Never "a read nothing uses".
    auto templates = [](const ojson& st) {
      std::set<std::string> out;
      for (const auto& f : member(st, "fields"))
        if (str(member(f, "source"), "kind") == "template") out.insert(str(member(f, "source"), "text"));
      return out;
    };
    for (std::size_t k = 0; k < steps.size(); ++k) {
      if (str(steps[k], "access") != "read") continue;
      const auto keys = templates(steps[k]);
      for (std::size_t j = k + 1; j < steps.size() && !keys.empty(); ++j) {
        if (str(steps[j], "access") != "write" || str(steps[j], "system") != str(steps[k], "system")) continue;
        for (const auto& t : templates(steps[j]))
          if (keys.count(t) && member(steps[k], "n").is_number_integer()) relied_on.insert(steps[k]["n"].get<long long>());
      }
    }
    for (std::size_t k = 0; k < steps.size(); ++k) {
      const auto& s = steps[k];
      const long long n = member(s, "n").is_number_integer() ? s["n"].get<long long>() : 0;
      // Search, then create only when it found nothing: one create-if-missing call, if the system has one.
      if (str(s, "access") == "read" && k + 1 < steps.size()) {
        const auto& next = steps[k + 1];
        if (str(next, "access") == "write" && str(next, "system") == str(s, "system") && member(next, "only_if").is_object() &&
            member(next["only_if"], "step") == member(s, "n") && str(next["only_if"], "found") == "nothing")
          optimizations.push_back(
              {{"kind", "combine search and create"},
               {"service", svc},
               {"subject", svc + " (" + str(s, "operation") + ", then " + str(next, "operation") + ")"},
               {"evidence", "step " + member(next, "n").dump() + " (" + str(next, "operation") + ") is made only when step " + std::to_string(n) +
                                " (" + str(s, "operation") + ") finds nothing: " + str(next["only_if"], "support")},
               {"gain", "one call instead of two for each new case, and no window between the search and the create"},
               {"basis", "observed (the branch in the recordings)"},
               {"needs", "a create-if-missing (upsert) operation on " + str(s, "system") + ", or a unique key there"},
               {"status", not_rehearsed}});
      }
      // A read nothing relies on: a guard for cases the recordings never show, or waste.
      if (str(s, "access") == "read" && !relied_on.count(n))
        optimizations.push_back(
            {{"kind", "a read nothing uses"},
             {"service", svc},
             {"subject", svc + " (" + str(s, "operation") + ")"},
             {"evidence", "step " + std::to_string(n) + " (" + str(s, "operation") + "): no later step uses its result or branches on it, in " +
                              member(p, "cases_on_main_path").dump() + " recorded " + str(p, "case")},
             {"gain", "one call less per case, if it's waste"},
             {"basis", "observed"},
             {"needs", "a person: it may be a guard for a case the recordings never show (keep it), or waste (drop it)"},
             {"status", "a question first"}});
    }
  }
  // The same work done more than once (from the model): implementations of a capability that cover
  // exactly the same things. Implementations covering different parts (one sets "processing",
  // another "completed") split the work between them: that's not a duplicate. One finding per set of
  // components, with every capability they duplicate.
  std::map<std::vector<std::string>, std::vector<std::string>> duplicated;  // components -> "capability: what"
  for (const auto& c : member(model, "capabilities")) {
    std::map<std::vector<std::string>, std::vector<std::string>> by_cover;
    for (const auto& i : member(c, "implementations")) {
      std::vector<std::string> cover;
      for (const auto& x : member(i, "covers"))
        if (x.is_string()) cover.push_back(x.get<std::string>());
      std::sort(cover.begin(), cover.end());
      by_cover[cover].push_back(str(i, "component"));
    }
    for (auto& [cover, who] : by_cover) {
      if (who.size() < 2 || cover.empty() || only_reads(cover)) continue;
      std::sort(who.begin(), who.end());
      duplicated[who].push_back(str(c, "name") + " (" + join(cover, "; ") + ")");
    }
  }
  for (const auto& [who, what] : duplicated)
    optimizations.push_back({{"kind", "the same work, done more than once"},
                             {"service", nullptr},
                             {"subject", join(who, " and ")},
                             {"evidence", join(who, " and ") + " each do: " + join(what, ", ") + " (the model's capabilities)"},
                             {"gain", "one implementation to run and maintain instead of " + std::to_string(who.size())},
                             {"basis", "observed and static (the model's capabilities)"},
                             {"needs", "keep one: the model's replaceability classes say which can go"},
                             {"status", "evidence in the model; the stage that removes one rehearses it"}});
  return optimizations;
}

ojson build_proposal(const ProposalInputs& in) {
  const ojson& before = in.before;
  if (!member(before, "systems").is_array()) throw IrError("proposal: the before model has no systems (optum model -f json)");
  for (const auto& p : in.plans)
    if (!member(p, "steps").is_array()) throw IrError("proposal: a plan without steps (optum plan-service -f json)");

  const std::set<std::string> retire(in.retire.begin(), in.retire.end());
  const ojson& simp = member(before, "simplicity");

  // Which component each service replaces.
  std::map<std::string, std::string> replaced_by;  // component -> service
  std::vector<std::string> services;
  auto service_name = [](const ojson& plan) {
    return "service for " + str(plan, "target");
  };
  for (const auto& p : in.plans) {
    services.push_back(service_name(p));
    for (const auto& t : plan_targets(p)) replaced_by[t] = service_name(p);
  }
  for (const auto& h : in.hand_built) {
    services.push_back(h.name);
    for (const auto& c : h.replaces) replaced_by[c] = h.name;
  }

  ojson warnings = ojson::array();
  std::set<std::string> component_ids;
  for (const auto& c : member(before, "components")) component_ids.insert(str(c, "id"));
  for (const auto& [comp, svc] : replaced_by)
    if (!component_ids.count(comp))
      warnings.push_back(svc + " replaces " + comp + ", which the before model doesn't have");

  // ----------------------------------------------------------------------------------- today
  std::set<std::string> paid, used, unobserved;
  for (const auto& p : member(member(simp, "services_paid_for"), "paid")) {
    paid.insert(str(p, "system"));
    if (member(p, "used").is_boolean() && p["used"].get<bool>()) used.insert(str(p, "system"));
    if (!member(p, "used").is_boolean()) unobserved.insert(str(p, "system"));  // no recordings: unknown, never "unused"
  }
  std::map<std::string, std::string> retired_earlier;  // system -> since
  for (const auto& r : member(member(simp, "services_paid_for"), "retired")) retired_earlier[str(r, "system")] = str(r, "since");
  std::map<std::string, long long> glue_lines;
  for (const auto& g : member(member(simp, "lines_of_glue"), "components"))
    if (member(g, "lines").is_number_integer()) glue_lines[str(g, "component")] = g["lines"].get<long long>();

  ojson today_systems = ojson::array();
  std::set<std::string> system_names;
  for (const auto& s : before["systems"]) {
    const std::string name = str(s, "name");
    system_names.insert(name);
    today_systems.push_back({{"name", name},
                             {"paid_for", paid.count(name) > 0},
                             {"class", str(member(s, "replaceability"), "class")},
                             {"fate", retire.count(name)            ? "retired by this stage"
                                      : retired_earlier.count(name) ? "retired earlier (" + retired_earlier[name] + ")"
                                                                    : "kept"}});
  }
  if (!member(before, "window").is_array() || member(before, "window").empty() || member(before, "window")[0].is_null())
    warnings.push_back("the before model has no recordings: nothing about use was observed, so whether each system is used, and "
                       "every traffic figure, is unknown. Record a window before retiring anything");
  for (const auto& r : retire)
    if (!system_names.count(r)) warnings.push_back("the stage retires " + r + ", which the before model doesn't name");

  ojson today_components = ojson::array();
  long long replaced_lines = 0, replaced_glue = 0;
  for (const auto& c : member(before, "components")) {
    const std::string id = str(c, "id");
    if (str(member(c, "replaceability"), "class") == "not_a_component") continue;
    std::set<std::string> touches;
    for (const auto& o : member(c, "operations")) touches.insert(str(o, "system"));
    std::vector<std::string> on_retired;
    for (const auto& t : touches)
      if (retire.count(t)) on_retired.push_back(t);
    const auto rb = replaced_by.find(id);
    ojson comp = {{"id", id},
                  {"class", str(member(c, "replaceability"), "class")},
                  {"systems", std::vector<std::string>(touches.begin(), touches.end())},
                  {"glue_lines", glue_lines.count(id) ? ojson(glue_lines[id]) : ojson(nullptr)},
                  {"fate", rb != replaced_by.end() ? "replaced by " + rb->second : "stays"}};
    today_components.push_back(comp);
    if (rb != replaced_by.end() && glue_lines.count(id)) {
      replaced_lines += glue_lines[id];
      ++replaced_glue;
    }
    // A component the stage leaves in place that still needs a system the stage retires.
    if (rb == replaced_by.end() && !on_retired.empty())
      warnings.push_back(id + " still uses " + join(on_retired) + ", which this stage retires: it must be replaced or moved too");
  }

  // Today's flows: what each replaced component does now, step by step (the plan's steps are its
  // observed behaviour, with their evidence).
  ojson today_flows = ojson::array();
  ojson proposed_flows = ojson::array();
  ojson proposed_services = ojson::array();
  ojson deltas = ojson::array();
  for (const auto& p : in.plans) {
    const std::string svc = service_name(p);
    ojson old_steps = ojson::array(), new_steps = ojson::array(), questions = ojson::array();
    for (const auto& s : p["steps"]) {
      ojson step = {{"n", member(s, "n")}, {"system", str(s, "system")}, {"operation", str(s, "operation")},
                    {"access", str(s, "access")}};
      if (member(s, "only_if").is_object()) step["only_if"] = s["only_if"];
      old_steps.push_back(step);
      ojson ns = step;
      if (retire.count(str(s, "system"))) {
        ns["system"] = svc;
        ns["was"] = str(s, "system");
        ns["moves_into"] = "the service's own store";
        deltas.push_back({{"kind", "step moves in"},
                          {"subject", svc},
                          {"detail", "step " + member(s, "n").dump() + " (" + str(s, "operation") + ") wrote to " + str(s, "system") +
                                         ", which this stage retires: the service keeps it in its own store"},
                          {"evidence", "the plan's step, and the stage's retirements"}});
      }
      new_steps.push_back(ns);
    }
    for (const auto& q : member(p, "questions")) questions.push_back(str(q, "question"));
    const ojson flow_head = {{"service", svc}, {"case", str(p, "case")}, {"cases", member(p, "cases")},
                             {"cases_on_main_path", member(p, "cases_on_main_path")}};
    ojson tf = flow_head;
    tf["by"] = join(plan_targets(p));
    tf["trigger"] = str(member(p, "trigger"), "old");
    tf["steps"] = old_steps;
    today_flows.push_back(tf);
    ojson pf = flow_head;
    pf["by"] = svc;
    pf["steps"] = new_steps;
    proposed_flows.push_back(pf);
    std::set<std::string> uses;
    for (const auto& s : new_steps)
      if (s["system"] != svc) uses.insert(s["system"].get<std::string>());
    proposed_services.push_back({{"name", svc},
                                 {"built", "generated from its plan"},
                                 {"replaces", plan_targets(p)},
                                 {"uses", std::vector<std::string>(uses.begin(), uses.end())},
                                 {"steps", new_steps.size()},
                                 {"standards", member(p, "standards")},
                                 {"questions", questions}});
    deltas.push_back({{"kind", "service added"},
                      {"subject", svc},
                      {"detail", "replaces " + join(plan_targets(p)) + "; " + std::to_string(new_steps.size()) + " steps"},
                      {"evidence", "its plan: " + std::to_string(member(p, "cases").is_number() ? p["cases"].get<long long>() : 0) +
                                       " recorded " + str(p, "case")}});
  }
  for (const auto& h : in.hand_built) {
    proposed_services.push_back({{"name", h.name}, {"built", "by hand, from the spec"}, {"replaces", h.replaces},
                                 {"uses", ojson::array()}, {"steps", nullptr}, {"standards", ojson::array()},
                                 {"questions", ojson::array()}});
    deltas.push_back({{"kind", "service added"}, {"subject", h.name}, {"detail", "replaces " + join(h.replaces) + "; built by hand"},
                      {"evidence", "declared"}});
  }

  // ---------------------------------------------------------------------------------- proposed
  ojson proposed_systems = ojson::array();
  for (const auto& s : today_systems) {
    const std::string fate = s["fate"].get<std::string>();
    ojson ps = {{"name", s["name"]}, {"paid_for", s["paid_for"]},
                {"status", fate == "retired by this stage" ? "retired" : fate == "kept" ? "kept" : fate}};
    proposed_systems.push_back(ps);
  }
  for (const auto& svc : services) proposed_systems.push_back({{"name", svc}, {"paid_for", false}, {"status", "new: owned"}});
  for (const auto& r : in.retire)
    deltas.push_back({{"kind", "system retired"},
                      {"subject", r},
                      {"detail", !paid.count(r)        ? "not a declared subscription"
                                 : used.count(r)       ? "a paid subscription, in use"
                                 : unobserved.count(r) ? "a paid subscription; its use wasn't observed (no recordings)"
                                                       : "a paid subscription, unused in the window"},
                      {"evidence", "the stage's retirements; the deployment"}});
  for (const auto& c : today_components)
    if (c["fate"].get<std::string>().rfind("replaced by ", 0) == 0)
      deltas.push_back({{"kind", "glue replaced"},
                        {"subject", c["id"]},
                        {"detail", (c["glue_lines"].is_number() ? c["glue_lines"].dump() + " lines of glue; " : std::string()) +
                                       c["fate"].get<std::string>()},
                        {"evidence", "the model's components and lines of glue"}});

  // ----------------------------------------------------------------------------------- numbers
  ojson numbers = ojson::array();
  if (in.after) {
    const ojson cmp = compare_models(before, *in.after);
    const bool holdings = in.link_before && in.link_after;
    for (const auto& f : member(cmp, "figures")) {
      // Where people are kept: measured from what the systems hold when that's given, not from the
      // traffic each window happened to see (it depends on how long each was watched).
      const std::string name = str(f, "name");
      if (holdings && (name.rfind("places a customer", 0) == 0 || name == "systems keeping customers" ||
                       name == "customers kept in more than one system"))
        continue;
      numbers.push_back(number(str(f, "name"), str(f, "unit"), member(f, "before"), member(f, "after"),
                               "measured (" + join([&] {
                                 std::vector<std::string> e;
                                 for (const auto& x : member(f, "evidence")) e.push_back(x.get<std::string>());
                                 return e;
                               }()) + ")",
                               "optum model --compare"));
    }
    for (const auto& p : member(cmp, "problems")) warnings.push_back("before and after: " + p.get<std::string>());
    for (const auto& w : member(cmp, "warnings")) warnings.push_back("before and after: " + w.get<std::string>());
  } else {
    long long paid_after = 0;
    for (const auto& p : paid)
      if (!retire.count(p)) ++paid_after;
    const ojson& lg = member(simp, "lines_of_glue");
    const long long lines = member(lg, "value").is_number() ? lg["value"].get<long long>() : 0;
    numbers.push_back(number("services paid for", "systems", static_cast<long long>(paid.size()), paid_after,
                             "projected (the stage's retirements)", "the before model; the stage"));
    numbers.push_back(number("lines of glue", "lines", lines, lines - replaced_lines, "projected (the glue the services replace)",
                             "the before model's lines of glue"));
    numbers.push_back(number("glue components", "components", static_cast<long long>(glue_lines.size()),
                             static_cast<long long>(glue_lines.size()) - replaced_glue, "projected", "the before model"));
  }
  if (in.link_before && in.link_after) {
    const ojson& pb = member(*in.link_before, "places");
    const ojson& pa = member(*in.link_after, "places");
    const std::string src = "optum link over every system's people";
    numbers.push_back(number("systems holding people", "systems", ojson(member(*in.link_before, "by_tool").size()),
                             ojson(member(*in.link_after, "by_tool").size()), "measured (holdings)", src));
    numbers.push_back(number("most places one person is kept", "systems", member(pb, "max"), member(pa, "max"), "measured (holdings)", src));
    numbers.push_back(number("people kept in more than one place", "people", member(pb, "in_more_than_one"),
                             member(pa, "in_more_than_one"), "measured (holdings)", src));
  }
  if (in.cost) {
    const ojson& m = member(*in.cost, "monthly");
    const std::string basis = cost_basis(*in.cost);
    numbers.push_back(number("cost a month", str(*in.cost, "currency"), member(m, "saas"), member(m, "owning"), basis, "optum cost"));
  }

  // -------------------------------------------------------------------------------------- data
  // Regulated records, by system: never merged or rewritten.
  std::map<std::string, std::set<std::string>> regulated;
  if (in.deployment && in.deployment->contains("systems"))
    for (const auto& [sys, v] : (*in.deployment)["systems"].items())
      if (v.is_object() && v.contains("regulated"))
        for (const auto& r : v["regulated"])
          if (r.is_string()) regulated[sys].insert(r.get<std::string>());
  ojson records = ojson::array();
  for (const auto& p : in.plans) {
    const std::string svc = service_name(p);
    for (const auto& s : p["steps"]) {
      const std::string op = str(s, "operation"), sys = str(s, "system");
      // A step that creates a record: an HTTP POST, or an RPC create. Updates change the case
      // record's own state and aren't copies.
      const bool rpc = op.rfind("rpc ", 0) == 0;
      const bool creates = rpc ? op.size() > 7 && op.compare(op.size() - 7, 7, ".create") == 0 : op.rfind("POST ", 0) == 0;
      if (!creates || str(s, "access") != "write") continue;
      std::string resource;
      if (rpc) {
        const std::string m = op.substr(4);
        resource = m.substr(0, m.rfind('.'));
      } else {
        resource = resource_name(op.substr(op.find(' ') + 1));
      }
      std::vector<std::string> copied, derived, constant, own;
      for (const auto& f : member(s, "fields")) {
        const std::string path = str(f, "path");
        if (path.rfind("path.", 0) == 0 || path.rfind("headers.", 0) == 0 || path.rfind("query.", 0) == 0) continue;
        const std::string kind = str(member(f, "source"), "kind");
        const std::string name = path.substr(path.rfind('.') + 1);
        if (kind == "copy") copied.push_back(name);
        else if (kind == "constant") constant.push_back(name);
        else if (kind == "template" || kind == "lookup") derived.push_back(name);
        else own.push_back(name);
      }
      const bool is_regulated = regulated.count(sys) && regulated[sys].count(resource);
      const bool moves_in = retire.count(sys) > 0;
      std::string cls = !own.empty() ? "holds data of its own" : !derived.empty() ? "derived from the case record" : "a pure copy of the case record";
      std::string proposal;
      if (is_regulated)
        proposal = "regulated (declared in the deployment): never merged or rewritten; kept as it is";
      else if (!own.empty())
        proposal = "holds values the plan can't explain from the case: stays a record of its own";
      else if (moves_in && derived.empty())
        proposal = "keep a reference to the case record instead: its " + std::to_string(copied.size()) +
                   " copied fields are already in the case record, so nothing is stored twice";
      else if (moves_in)
        proposal = "kept in the service, made from the case record; its copied fields could be references, its derived ones computed when read";
      else
        proposal = "a copy " + sys + " needs to work: stays there, linked by identity; after it's made, " + sys + " owns its fields";
      records.push_back({{"service", svc},
                         {"step", member(s, "n")},
                         {"system", moves_in ? svc : sys},
                         {"was", moves_in ? ojson(sys) : ojson(nullptr)},
                         {"record", resource},
                         {"made_from", str(p, "case")},
                         {"class", cls},
                         {"fields", {{"copied", copied}, {"derived", derived}, {"constant", constant}, {"own", own}}},
                         {"regulated", is_regulated},
                         {"proposal", proposal},
                         {"basis", "the plan's value sources, over " + member(p, "cases_on_main_path").dump() + " recorded " + str(p, "case")}});
      if (moves_in && !is_regulated && own.empty() && derived.empty())
        deltas.push_back({{"kind", "copy becomes a reference"},
                          {"subject", svc},
                          {"detail", "the " + resource + " record (step " + member(s, "n").dump() + ") copies " + std::to_string(copied.size()) +
                                         " fields of the case record: keep its id instead"},
                          {"evidence", "the plan's value sources"}});
    }
  }
  for (const auto& h : in.hand_built)
    records.push_back({{"service", h.name}, {"class", "unknown: built by hand, no plan says where its fields come from"},
                       {"proposal", "give it a plan (optum plan-service) to class its records"}});
  ojson data = {{"records_made", records}};
  if (in.link_before) data["same_people_before"] = shared_people(*in.link_before);
  if (in.link_after) data["same_people_after"] = shared_people(*in.link_after);

  // Optimizations: changes beyond like-for-like (find_optimizations).
  const ojson optimizations = find_optimizations(in.plans, before);

  ojson agreement = ojson::array();
  for (const auto& r : in.replays) {
    const ojson& s = member(r, "summary");
    agreement.push_back({{"service", "service for " + str(r, "target")},
                         {"case", str(r, "case")},
                         {"cases", member(s, "cases")},
                         {"equivalent", member(s, "equivalent")},
                         {"differ", member(s, "differs")},
                         {"not_covered", member(s, "not_covered")},
                         {"coverage", member(s, "coverage")},
                         {"basis", "replayed"}});
  }
  for (const auto& svc : proposed_services)
    if (svc["built"] == "generated from its plan" &&
        std::none_of(agreement.begin(), agreement.end(), [&](const ojson& a) { return a["service"] == svc["name"]; }))
      warnings.push_back(svc["name"].get<std::string>() + " has no replay: its agreement with today is unknown");

  ojson cost = nullptr;
  if (in.cost)
    cost = {{"decision", member(*in.cost, "decision")},
            {"break_even_months", member(*in.cost, "break_even_months")},
            {"firmness", member(*in.cost, "firmness")}};

  return {{"proposal_version", "0.1"},
          {"stage", in.stage},
          {"rules", "Assembled from Optum's own outputs, nothing invented: today from the before model and the plans "
                    "(a plan's steps are what the old component does); proposed from the plans, the services built by "
                    "hand and the stage's retirements; every number with its basis. Optum proposes the layout of systems, "
                    "flows and back end; the frontend is the developers'."},
          {"today", {{"window", member(before, "window")}, {"systems", today_systems}, {"components", today_components},
                     {"flows", today_flows}}},
          {"proposed", {{"systems", proposed_systems}, {"services", proposed_services}, {"flows", proposed_flows}}},
          {"deltas", deltas},
          {"numbers", numbers},
          {"data", data},
          {"optimizations", optimizations},
          {"agreement", agreement},
          {"cost", cost},
          {"warnings", warnings}};
}

std::string proposal_markdown(const ojson& p) {
  std::ostringstream md;
  md << "# Proposal: " << p["stage"].get<std::string>() << "\n\n" << p["rules"].get<std::string>() << "\n\n";
  if (!p["warnings"].empty()) {
    md << "## Warnings\n\n";
    for (const auto& w : p["warnings"]) md << "- " << w.get<std::string>() << "\n";
    md << "\n";
  }
  md << "## Systems\n\n| System | Today | Proposed |\n|---|---|---|\n";
  for (const auto& s : p["proposed"]["systems"]) {
    std::string today = "not there";
    for (const auto& t : p["today"]["systems"])
      if (t["name"] == s["name"])
        today = t["fate"].get<std::string>().rfind("retired earlier", 0) == 0 ? "retired" : t["paid_for"].get<bool>() ? "paid for" : "own";
    md << "| " << s["name"].get<std::string>() << " | " << today << " | " << s["status"].get<std::string>() << " |\n";
  }
  md << "\n## Flows\n\n";
  for (std::size_t i = 0; i < p["today"]["flows"].size(); ++i) {
    const auto& t = p["today"]["flows"][i];
    const auto& n = p["proposed"]["flows"][i];
    md << "**" << n["service"].get<std::string>() << "** (" << t["cases"].dump() << " recorded " << t["case"].get<std::string>()
       << ")\n\n| Step | Today (" << t["by"].get<std::string>() << ") | Proposed |\n|---|---|---|\n";
    for (std::size_t k = 0; k < t["steps"].size(); ++k) {
      const auto& a = t["steps"][k];
      const auto& b = n["steps"][k];
      auto show = [](const ojson& s) {
        std::string out = s["system"].get<std::string>() + ": `" + s["operation"].get<std::string>() + "`";
        if (s.contains("only_if")) out += " (only if step " + s["only_if"]["step"].dump() + " found nothing)";
        return out;
      };
      md << "| " << a["n"].dump() << " | " << show(a) << " | " << (b.contains("was") ? "kept in the service (was " + b["was"].get<std::string>() + ")" : show(b))
         << " |\n";
    }
    md << "\n";
  }
  md << "## Numbers\n\n| Figure | Today | Proposed | Change | Basis |\n|---|---|---|---|---|\n";
  for (const auto& n : p["numbers"])
    md << "| " << n["figure"].get<std::string>() << " (" << n["unit"].get<std::string>() << ") | " << n["today"].dump() << " | "
       << n["proposed"].dump() << " | " << n["change"].dump() << " | " << n["basis"].get<std::string>() << " |\n";
  if (!p["agreement"].empty()) {
    md << "\n## Agreement with today (replayed)\n\n";
    for (const auto& a : p["agreement"])
      md << "- " << a["service"].get<std::string>() << ": " << a["equivalent"].dump() << " of " << a["cases"].dump() << " "
         << a["case"].get<std::string>() << " equivalent, " << a["differ"].dump() << " differ, " << a["not_covered"].dump()
         << " not covered (coverage " << a["coverage"].dump() << "%)\n";
  }
  if (p.contains("data")) {
    const auto& d = p["data"];
    md << "\n## Data\n\n";
    for (const auto& r : d["records_made"]) {
      md << "- **" << r["service"].get<std::string>();
      if (r.contains("record")) md << ", " << r["record"].get<std::string>() << " (step " << r["step"].dump() << ")";
      md << ":** " << r["class"].get<std::string>();
      if (r.contains("fields")) {
        const auto& f = r["fields"];
        md << " (" << f["copied"].size() << " copied, " << f["derived"].size() << " derived, " << f["constant"].size() << " constant, "
           << f["own"].size() << " its own)";
      }
      md << ". " << r["proposal"].get<std::string>() << ".\n";
    }
    auto pairs = [&](const char* key, const char* title) {
      if (!d.contains(key) || d[key].empty()) return;
      md << "\n" << title << ": ";
      std::size_t shown = 0;
      for (const auto& x : d[key]) {
        if (shown++ == 6) break;
        md << (shown > 1 ? "; " : "") << x["systems"][0].get<std::string>() << " and " << x["systems"][1].get<std::string>() << " "
           << x["people"].dump();
      }
      md << ".\n";
    };
    pairs("same_people_before", "Systems holding the same people, before (pairs, most first)");
    pairs("same_people_after", "After");
  }
  if (p.contains("optimizations") && !p["optimizations"].empty()) {
    md << "\n## Optimizations (beyond like-for-like; not in the layout above)\n\n";
    for (const auto& o : p["optimizations"]) {
      md << "- **" << o["kind"].get<std::string>() << "**";
      if (o["service"].is_string()) md << " (" << o["service"].get<std::string>() << ")";
      md << ": " << o["evidence"].get<std::string>() << ". Gain: " << o["gain"].get<std::string>() << ". Needs: "
         << o["needs"].get<std::string>() << ". *" << o["status"].get<std::string>() << ".*\n";
    }
  }
  md << "\n## What changes\n\n";
  for (const auto& d : p["deltas"])
    md << "- **" << d["kind"].get<std::string>() << ":** " << d["subject"].get<std::string>() << ": " << d["detail"].get<std::string>() << "\n";
  if (p["cost"].is_object())
    md << "\n**Cost case:** " << p["cost"]["decision"].dump() << ", break-even " << p["cost"]["break_even_months"].dump()
       << " months. " << p["cost"]["firmness"].get<std::string>() << ".\n";
  bool any_q = false;
  for (const auto& s : p["proposed"]["services"])
    for (const auto& q : s["questions"]) {
      if (!any_q) md << "\n## Questions the plans ask\n\n";
      any_q = true;
      md << "- " << s["name"].get<std::string>() << ": " << q.get<std::string>() << "\n";
    }
  return md.str();
}

}  // namespace optum
