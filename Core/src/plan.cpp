#include "optum/plan.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "optum/infer.hpp"
#include "optum/ir.hpp"

namespace optum {
namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

// --------------------------------------------------------------------------------- recordings

struct Rec {
  double t = 0;
  std::string tool, client, method, raw_path, path_t, op, label;
  bool rpc = false;
  std::string model, rmethod;
  json values;  // what it sends: rpc positional args (after model and method), or the HTTP body
  json resp;    // what came back: the rpc result, or the HTTP body
  std::string case_id;
};

double seconds(const std::string& t) {
  int y = 0, mo = 0, d = 0, h = 0, mi = 0;
  double s = 0;
  if (std::sscanf(t.c_str(), "%d-%d-%dT%d:%d:%lf", &y, &mo, &d, &h, &mi, &s) != 6) return 0;
  y -= mo <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const int yoe = y - era * 400;
  const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (static_cast<double>(era) * 146097 + doe - 719468) * 86400.0 + h * 3600.0 + mi * 60.0 + s;
}

const json& at(const json& j, const char* k) {
  static const json none;
  return j.is_object() && j.contains(k) ? j[k] : none;
}

Rec parse(const std::string& tool, const json& r) {
  Rec e;
  e.tool = tool;
  e.t = seconds(r.value("started", ""));
  e.client = at(r, "client").is_string() ? r["client"].get<std::string>() : "";
  e.method = r.value("method", "");
  e.raw_path = r.value("path", "");
  e.path_t = template_path(e.raw_path);
  const json& body = at(at(r, "request"), "body");
  const json& params = at(body, "params");
  const json& args = at(params, "args");
  if (at(params, "service") == "object" && args.is_array() && args.size() >= 5 && args[3].is_string() && args[4].is_string()) {
    e.rpc = true;
    e.model = args[3].get<std::string>();
    e.rmethod = args[4].get<std::string>();
    e.values = json::array();
    for (std::size_t i = 5; i < args.size(); ++i) e.values.push_back(args[i]);
    e.resp = at(at(at(r, "response"), "body"), "result");
    e.op = "rpc " + e.model + "." + e.rmethod;
    e.label = e.op;
  } else {
    e.values = body;
    e.resp = at(at(r, "response"), "body");
    e.op = e.method + " " + e.path_t;
    e.label = e.op;
    if (body.is_object() && body.contains("status") && body["status"].is_string()) {
      e.label += " (status " + body["status"].get<std::string>() + ")";
    }
  }
  return e;
}

// --------------------------------------------------------------------------------- values

using Flat = std::vector<std::pair<std::string, json>>;

void flatten(const json& v, const std::string& p, Flat& out, int depth = 0) {
  if (depth > 12) return;
  if (v.is_object()) {
    for (const auto& [k, x] : v.items()) flatten(x, p.empty() ? k : p + "." + k, out, depth + 1);
  } else if (v.is_array()) {
    for (std::size_t i = 0; i < v.size(); ++i) flatten(v[i], p + "[" + std::to_string(i) + "]", out, depth + 1);
  } else if (!v.is_null()) {
    out.emplace_back(p, v);
  }
}

bool as_number(const json& v, double& out) {
  if (v.is_number()) {
    out = v.get<double>();
    return true;
  }
  if (v.is_string()) {
    const auto& s = v.get_ref<const std::string&>();
    if (s.empty()) return false;
    char* end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return end && *end == '\0' && std::any_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
  }
  return false;
}

// Equal, and whether a number had to be read from a string (or the other way) to make it so.
bool same(const json& a, const json& b, bool& converted) {
  converted = false;
  if (a.type() == b.type() && !a.is_number()) return a == b;
  double x = 0, y = 0;
  if (as_number(a, x) && as_number(b, y)) {
    converted = a.is_string() != b.is_string();
    return std::fabs(x - y) < 1e-9;
  }
  return false;
}

std::string text(const json& v) { return v.is_string() ? v.get<std::string>() : v.dump(); }

std::string id_text(const json& v) {
  if (v.is_number_integer()) return std::to_string(v.get<long long>());
  if (v.is_string()) {
    const auto& s = v.get_ref<const std::string&>();
    if (!s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) return s;
  }
  return "";
}

void merge_into(json& dst, const json& src) {
  if (!src.is_object()) return;
  if (!dst.is_object()) dst = json::object();
  for (const auto& [k, v] : src.items()) {
    if (v.is_object() && dst.contains(k) && dst[k].is_object()) merge_into(dst[k], v);
    else dst[k] = v;
  }
}

// Per case and element: the values found at one general path.
using Values = std::map<std::string, std::map<long, json>>;  // case -> element index (-1: scalar) -> value

struct Source {
  std::string kind;  // copy, template, lookup, constant, unknown
  std::string from, prefix, suffix;
  json value;
  bool converted = false;
  std::size_t support = 0, of = 0;
  std::vector<std::string> contradicted;
};

// A constant that looks like a record id in another system (a setting copied as a number): the
// last named key ends in _id, or in _ids with the value at the innermost list (where a list of ids
// sits; the outer positions hold structural codes). Zero is never an id.
bool id_like(const std::string& path, const json& value) {
  if (!value.is_number_integer() || value.get<long long>() <= 0) return false;
  const auto cut = path.find_last_of('.');
  const std::string tail_key = cut == std::string::npos ? path : path.substr(cut + 1);
  const std::string key = tail_key.substr(0, tail_key.find('['));
  const auto indices = std::count(tail_key.begin(), tail_key.end(), '[');
  if (key.ends_with("_id")) return true;
  return key.ends_with("_ids") && indices >= 3;
}

}  // namespace

ojson plan_service_impl(const PlanInputs& in, ojson* cases_out);

ojson plan_service(const PlanInputs& in) { return plan_service_impl(in, nullptr); }

ojson plan_cases(const PlanInputs& in) {
  ojson out = ojson::object();
  plan_service_impl(in, &out);
  return out;
}

ojson plan_service_impl(const PlanInputs& in, ojson* cases_out) {
  const ojson& m = in.model;
  // The target, its operations, and the case the model found.
  // The target: one component, several, or a capability's implementations (planned as one: steps
  // are named by what they do, so the same work done by different old components lines up).
  std::vector<std::string> targets = in.targets;
  if (!in.target.empty()) targets.push_back(in.target);
  std::string target_name = targets.size() == 1 ? targets[0] : "";
  if (!in.capability.empty()) {
    for (const auto& cap : m.value("capabilities", ojson::array())) {
      if (cap["name"] != in.capability) continue;
      for (const auto& im : cap["implementations"]) targets.push_back(im["component"].get<std::string>());
    }
    if (targets.empty()) throw IrError("plan-service: no capability '" + in.capability + "' in the model");
    target_name = "capability:" + in.capability;
  }
  std::sort(targets.begin(), targets.end());
  targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
  if (targets.empty()) throw IrError("plan-service: name a --target or a --capability");
  if (target_name.empty()) {
    for (const auto& t : targets) target_name += (target_name.empty() ? "" : "+") + t;
  }
  std::vector<const ojson*> comps;
  for (const auto& t : targets) {
    const ojson* found = nullptr;
    for (const auto& c : m["components"]) {
      if (c["id"] == t) found = &c;
    }
    if (!found) throw IrError("plan-service: no component '" + t + "' in the model");
    comps.push_back(found);
  }
  std::string old_trigger;
  std::set<std::string> seen_triggers;  // whole entries: "schedule" is not the same as "...a scheduler..."
  for (const auto* c : comps) {
    const std::string tr = (*c)["trigger"].get<std::string>();
    if (seen_triggers.insert(tr).second) old_trigger += (old_trigger.empty() ? "" : "; ") + tr;
  }
  if (!m.contains("workflows") || !m["workflows"].contains("case") || !m["workflows"]["case"].is_string()) {
    throw IrError("plan-service: the model has no workflow (run optum model with --recordings)");
  }
  const std::string case_name = m["workflows"]["case"].get<std::string>();
  const std::string case_system = case_name.substr(0, case_name.find(' '));
  const std::string case_resource = case_name.substr(case_name.find(' ') + 1);
  std::string singular = case_resource;
  if (singular.size() > 1 && singular.back() == 's') singular.pop_back();
  std::set<std::string> target_ops;  // "system|operation"
  for (const auto* c : comps) {
    for (const auto& o : (*c)["operations"]) target_ops.insert(o["system"].get<std::string>() + "|" + o["operation"].get<std::string>());
  }

  // The clients that run the target (the deployment's runs).
  std::ifstream dep_in(in.deployment);
  if (!dep_in) throw IrError(in.deployment.string() + ": cannot open");
  const json dep = json::parse(dep_in);
  std::set<std::string> clients;
  if (dep.contains("runs")) {
    for (const auto& [client, pats] : dep["runs"].items()) {
      for (const auto& p : pats) {
        const std::string pat = p.get<std::string>();
        for (const auto& t : targets) {
          const bool hit = !pat.empty() && pat.back() == '*' ? t.starts_with(pat.substr(0, pat.size() - 1)) : pat == t;
          if (hit) clients.insert(client);
        }
      }
    }
  }
  if (clients.empty()) throw IrError("plan-service: the deployment says nothing runs " + target_name);

  InferOptions io;
  io.recordings = in.recordings;
  const auto by_tool = load_recordings(io);

  // Case snapshots: every record of the case's kind, assembled from all traffic to its system.
  std::map<std::string, json> snap;  // every case record's final state (which cases exist, unique values)
  std::map<std::string, std::vector<std::pair<double, json>>> updates;  // case -> (time, what was seen)
  std::vector<Rec> target, inbound, all_reads, typed_events;
  const std::string one = "/" + case_resource + "/{}", many = "/" + case_resource;
  for (const auto& [tool, recs] : by_tool) {
    for (const auto& r : recs) {
      Rec e = parse(tool, r);
      if (tool == case_system && e.path_t.ends_with(one)) {
        const std::string id = e.raw_path.substr(e.raw_path.rfind('/') + 1);
        if (e.values.is_object()) merge_into(snap[id], e.values), updates[id].emplace_back(e.t, e.values);
        if (e.resp.is_object()) merge_into(snap[id], e.resp), updates[id].emplace_back(e.t, e.resp);
      } else if (tool == case_system && e.path_t.ends_with(many)) {
        if (e.resp.is_object() && !id_text(at(e.resp, "id")).empty()) {
          merge_into(snap[id_text(e.resp["id"])], e.resp);
          updates[id_text(e.resp["id"])].emplace_back(e.t, e.resp);
        }
        if (e.resp.is_array()) {
          for (const auto& x : e.resp) {
            if (!id_text(at(x, "id")).empty()) merge_into(snap[id_text(x["id"])], x), updates[id_text(x["id"])].emplace_back(e.t, x);
          }
        }
      }
      if (clients.count(tool) && e.method == "POST" && e.values.is_object()) inbound.push_back(e);  // events it received
      if (cases_out) {
        const bool read = e.rpc ? (e.rmethod.starts_with("search") || e.rmethod == "read" || e.rmethod == "search_count")
                                : e.method == "GET";
        if (read) all_reads.push_back(e);
        if (e.method == "POST" && e.values.is_object() && e.values.contains("type") && e.values["type"].is_string()) typed_events.push_back(e);
      }
      if (clients.count(e.client) && target_ops.count(tool + "|" + e.op)) target.push_back(std::move(e));
    }
  }
  std::stable_sort(target.begin(), target.end(), [](const Rec& a, const Rec& b) { return a.t < b.t; });
  for (auto& [id, ups] : updates) std::stable_sort(ups.begin(), ups.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  // A case record as it was known strictly before time t (a step never sees what it, or a later step, wrote).
  auto snapshot_at = [&](const std::string& id, double t) {
    json out = json::object();
    for (const auto& [ut, v] : updates[id]) {
      if (ut >= t) break;
      merge_into(out, v);
    }
    return out;
  };

  // Values unique to one case (a customer's email): evidence that a call is about that case.
  std::map<std::string, std::set<std::string>> where;
  for (const auto& [id, obj] : snap) {
    Flat f;
    flatten(obj, "", f);
    for (const auto& [p, v] : f) {
      if (v.is_string() && v.get_ref<const std::string&>().size() >= 5 && id_text(v).empty()) where[v.get<std::string>()].insert(id);
    }
  }

  // Tie each of the target's calls to its case, by the strongest evidence available.
  std::map<std::string, std::string> linked;  // "model|id" -> case
  std::map<std::string, long long> unlinked;
  std::map<std::string, long long> link_basis;
  for (auto& e : target) {
    std::string c, why;
    if (!e.rpc && e.tool == case_system && e.path_t.ends_with(one)) {
      c = e.raw_path.substr(e.raw_path.rfind('/') + 1);
      why = "its own id";
    }
    if (c.empty() && e.rpc && !e.values.empty()) {
      // The record a call acts on: the first id in its first argument, however deeply it is nested
      // (action_post([[2031]]) and action_post([2031]) both name invoice 2031).
      const json* first = &e.values[0];
      while (first->is_array() && !first->empty()) first = &(*first)[0];
      const std::string id = id_text(*first);
      const auto it = linked.find(e.model + "|" + id);
      if (!id.empty() && it != linked.end()) {
        c = it->second;
        why = "a record an earlier call created for it";
      }
    }
    if (c.empty()) {
      Flat f;
      flatten(e.values, "", f);
      std::set<std::string> by_field, by_value, by_text;
      for (const auto& [p, v] : f) {
        const std::string last = p.substr(p.find_last_of(".]") == std::string::npos ? 0 : p.find_last_of(".]") + 1);
        if ((last == singular + "_id" || last == singular) && snap.count(id_text(v))) by_field.insert(id_text(v));
        if (v.is_string()) {
          const auto w = where.find(v.get<std::string>());
          if (w != where.end() && w->second.size() == 1) by_value.insert(*w->second.begin());
          const auto& s = v.get_ref<const std::string&>();
          if (std::any_of(s.begin(), s.end(), [](char ch) { return std::isalpha(static_cast<unsigned char>(ch)); })) {
            std::string tok;
            for (std::size_t k = 0; k <= s.size(); ++k) {
              if (k < s.size() && std::isdigit(static_cast<unsigned char>(s[k]))) tok += s[k];
              else {
                if (!tok.empty() && snap.count(tok)) by_text.insert(tok);
                tok.clear();
              }
            }
          }
        }
      }
      if (by_field.size() == 1) c = *by_field.begin(), why = "a field named " + singular + "_id";
      else if (by_value.size() == 1) c = *by_value.begin(), why = "a value only that " + singular + " has";
      else if (by_text.size() == 1) c = *by_text.begin(), why = "text mentioning the " + singular + " (weaker)";
    }
    if (c.empty() || !snap.count(c)) {
      unlinked[e.label]++;
      continue;
    }
    e.case_id = c;
    link_basis[why]++;
    if (e.rpc && e.rmethod == "create" && !id_text(e.resp).empty()) linked[e.model + "|" + id_text(e.resp)] = c;
  }

  // Calls not yet tied (a customer search for an email several orders share) are tied by how their
  // result is used: the result of the search is the partner a later call sends for that order.
  // A result used for several orders ties the call to each of them.
  std::vector<Rec> shared;
  for (const auto& e : target) {
    if (!e.case_id.empty()) continue;
    std::vector<json> results;
    if (e.resp.is_array()) {
      for (const auto& x : e.resp) if (x.is_number_integer()) results.push_back(x);
    } else if (e.resp.is_number_integer()) {
      results.push_back(e.resp);
    }
    if (results.empty()) continue;
    // The order whose call next uses the result (a search made for one order, reused later for
    // another order of the same customer, belongs to the first).
    std::set<std::string> users;
    double first_use = 1e300;
    for (const auto& f : target) {
      if (f.case_id.empty() || f.t < e.t || f.t > e.t + 3600 || &f == &e) continue;
      Flat ff;
      flatten(f.values, "", ff);
      bool uses = false;
      for (const auto& [p, v] : ff) {
        for (const auto& r : results) uses = uses || (v == r && !id_text(v).empty() && p.find("_id") != std::string::npos);
      }
      if (!uses) continue;
      if (f.t < first_use) first_use = f.t, users.clear();
      if (f.t == first_use) users.insert(f.case_id);
    }
    for (const auto& c : users) {
      Rec copy = e;
      copy.case_id = c;
      shared.push_back(std::move(copy));
      link_basis["its result is used by a later call for that " + singular]++;
    }
    if (!users.empty()) unlinked[e.label]--;
  }
  for (auto it = unlinked.begin(); it != unlinked.end();) it = it->second <= 0 ? unlinked.erase(it) : std::next(it);
  target.insert(target.end(), shared.begin(), shared.end());
  std::stable_sort(target.begin(), target.end(), [](const Rec& a, const Rec& b) { return a.t < b.t; });

  // Events the target received, tied to their case by a field named after it: the latest one before
  // a case's first step is that case's event (a source like any other: "event.data.object.id").
  std::map<std::string, long long> event_case_field;  // the path in the event that held the case id -> how often
  std::vector<std::pair<std::string, const Rec*>> events;  // case, event
  for (const auto& e : inbound) {
    Flat f;
    flatten(e.values, "", f);
    for (const auto& [p, v] : f) {
      const std::string last = p.substr(p.find_last_of(".]") == std::string::npos ? 0 : p.find_last_of(".]") + 1);
      if ((last == singular + "_id" || last == singular) && snap.count(id_text(v))) {
        events.emplace_back(id_text(v), &e);
        event_case_field[p]++;
        break;
      }
    }
  }

  // Each case's steps (repeats collapsed); the path most cases follow is the plan's.
  std::map<std::string, std::vector<const Rec*>> per_case;
  for (const auto& e : target) {
    if (e.case_id.empty()) continue;
    auto& v = per_case[e.case_id];
    if (v.empty() || v.back()->label != e.label) v.push_back(&e);
  }
  std::map<std::vector<std::string>, std::vector<std::string>> paths;  // labels -> cases
  for (const auto& [c, v] : per_case) {
    std::vector<std::string> labels;
    for (const Rec* e : v) labels.push_back(e->label);
    paths[labels].push_back(c);
  }
  std::vector<std::string> main_path;
  std::vector<std::string> main_cases;
  for (const auto& [labels, cs] : paths) {
    if (cs.size() > main_cases.size() || (cs.size() == main_cases.size() && labels.size() > main_path.size())) {
      main_path = labels;
      main_cases = cs;
    }
  }

  ojson questions = ojson::array();
  for (const auto& [labels, cs] : paths) {
    if (labels == main_path) continue;
    std::string seq;
    for (const auto& l : labels) seq += (seq.empty() ? "" : " → ") + l;
    questions.push_back({{"about", "path: " + seq},  // the path itself: each one answered on its own
                         {"question", std::to_string(cs.size()) + " " + case_resource + " took this path instead. Should the "
                                                                                     "replacement do that too, and when?"}});
  }

  // Where every value of every step comes from.
  ojson steps = ojson::array();
  std::vector<std::string> step_sources;  // per step: its result's name ("step2.result")
  for (std::size_t k = 0; k < main_path.size(); ++k) {
    std::map<std::string, Values> targets_v;  // general path -> values
    std::map<std::string, Values> sources;  // general path -> values
    bool is_rpc = false;
    std::string system, op;
    // First the raw values, then the data lists among them, then the general paths.
    std::vector<std::tuple<std::string, Flat, Flat, bool>> raw;  // case, target values, source values, rpc
    for (const auto& c : main_cases) {
      const Rec* e = per_case[c][k];
      is_rpc = e->rpc;
      system = e->tool;
      op = e->op;
      Flat tf;
      flatten(e->values, e->rpc ? "args" : "body", tf);
      if (!e->rpc && e->path_t.ends_with("{}")) tf.emplace_back("path.id", json(e->raw_path.substr(e->raw_path.rfind('/') + 1)));
      Flat sf;
      flatten(snapshot_at(c, e->t), singular, sf);
      const Rec* ev = nullptr;
      for (const auto& [ec, er] : events) {
        if (ec == c && er->t <= per_case[c][0]->t && er->t > per_case[c][0]->t - 3600 && (!ev || er->t > ev->t)) ev = er;
      }
      if (ev) flatten(ev->values, "event", sf);
      for (std::size_t j = 0; j < k; ++j) {
        const Rec* prev = per_case[c][j];
        if (prev->resp.is_object() || prev->resp.is_array()) flatten(prev->resp, "step" + std::to_string(j + 1) + ".result", sf);
        else if (!prev->resp.is_null()) sf.emplace_back("step" + std::to_string(j + 1) + ".result", prev->resp);
      }
      raw.emplace_back(c, std::move(tf), std::move(sf), e->rpc);
    }
    // A list position is a data list when its elements are records (the path goes on after it)
    // and some case has a second element there.
    auto data_lists = [](const std::vector<const Flat*>& flats, std::size_t skip_first_for_rpc) {
      std::set<std::string> out;
      for (const Flat* f : flats) {
        for (const auto& [p, v] : *f) {
          std::string skel;
          std::size_t i = 0, brackets = 0;
          while (i < p.size()) {
            if (p[i] != '[') { skel += p[i++]; continue; }
            const auto close = p.find(']', i);
            const std::string inner = p.substr(i + 1, close - i - 1);
            ++brackets;
            skel += "[#]";
            const bool container = close + 1 < p.size();
            if (container && !(skip_first_for_rpc && brackets == 1) && std::stol(inner) >= 1) out.insert(skel);
            i = close + 1;
          }
        }
      }
      return out;
    };
    std::vector<const Flat*> tfs, sfs;
    for (const auto& r : raw) tfs.push_back(&std::get<1>(r)), sfs.push_back(&std::get<2>(r));
    const std::set<std::string> t_lists = data_lists(tfs, is_rpc ? 1 : 0), s_lists = data_lists(sfs, 0);
    auto gen = [](const std::string& p, const std::set<std::string>& lists) -> std::pair<std::string, long> {
      std::string skel;
      std::size_t i = 0;
      while (i < p.size()) {
        if (p[i] != '[') { skel += p[i++]; continue; }
        const auto close = p.find(']', i);
        skel += "[#]";
        if (lists.count(skel)) return {p.substr(0, i) + "[*]" + p.substr(close + 1), std::stol(p.substr(i + 1, close - i - 1))};
        i = close + 1;
      }
      return {p, -1};
    };
    for (const auto& [c, tf, sf, rpc] : raw) {
      (void)rpc;
      for (const auto& [p, v] : tf) {
        const auto [g, i] = gen(p, t_lists);
        targets_v[g][c][i] = v;
      }
      for (const auto& [p, v] : sf) {
        const auto [g, i] = gen(p, s_lists);
        sources[g][c][i] = v;
      }
    }
    ojson fields = ojson::array();
    for (const auto& [tp, per] : targets_v) {
      const std::size_t of = per.size();
      Source best;
      best.kind = "unknown";
      best.of = of;
      auto consider = [&](Source s) {
        auto rank = [&](const Source& x) {
          const int full = x.support == x.of ? 1 : 0;
          const int pref = x.kind == "copy" && x.from.starts_with("step") ? 3 : x.kind == "copy" ? 4 : x.kind == "lookup" ? 3
                           : x.kind == "template" ? 2 : x.kind == "constant" ? 1 : 0;
          // On a tie, the case's own record is the more direct evidence than the event that named it.
          const int own = x.from.starts_with(singular + ".") ? 1 : 0;
          return std::tuple<int, std::size_t, int, int>(full, x.support, pref, own);
        };
        if (rank(s) > rank(best)) best = std::move(s);
      };
      // Copies and lookups: a source with the same shape, equal in every case and element.
      for (const auto& [sp, sper] : sources) {
        Source s;
        s.kind = sp.starts_with("step") ? "lookup" : "copy";
        s.from = sp;
        s.of = of;
        for (const auto& [c, elems] : per) {
          const auto sit = sper.find(c);
          bool ok = sit != sper.end() && sit->second.size() == elems.size();
          for (const auto& [i, v] : elems) {
            if (!ok) break;
            const auto vit = sit->second.find(i);
            bool conv = false;
            ok = vit != sit->second.end() && same(v, vit->second, conv);
            s.converted = s.converted || conv;
          }
          if (ok) ++s.support;
          else if (s.contradicted.size() < 5) s.contradicted.push_back(c);
        }
        // A source that never varies is no evidence that values flow from it (a field that is always
        // 0 "matches" every 0): only a varying source makes a copy or a lookup.
        std::set<std::string> distinct;
        for (const auto& [c, el] : sper) {
          for (const auto& [i, v] : el) distinct.insert(v.dump());
        }
        if (s.support > 0 && distinct.size() >= 2) consider(s);
      }
      // Patterns: the target text is a source's value with a fixed text before and after it.
      for (const auto& [sp, sper] : sources) {
        Source s;
        s.kind = "template";
        s.from = sp;
        s.of = of;
        bool shape = true;
        for (const auto& [c, elems] : per) {
          const auto sit = sper.find(c);
          if (elems.size() != 1 || elems.count(-1) == 0 || sit == sper.end() || sit->second.count(-1) == 0) {
            shape = false;
            break;
          }
          const json& tv = elems.at(-1);
          const std::string sv = text(sit->second.at(-1));
          if (!tv.is_string() || sv.empty()) {
            shape = false;
            break;
          }
          const std::string t = tv.get<std::string>();
          const auto pos = t.find(sv);
          if (pos == std::string::npos || t == sv) {
            if (s.contradicted.size() < 5) s.contradicted.push_back(c);
            continue;
          }
          const std::string pre = t.substr(0, pos), suf = t.substr(pos + sv.size());
          if (s.support == 0 && s.contradicted.empty()) s.prefix = pre, s.suffix = suf;
          if (pre == s.prefix && suf == s.suffix) ++s.support;
          else if (s.contradicted.size() < 5) s.contradicted.push_back(c);
        }
        // As for copies: a pattern around a source that never varies is a coincidence, not evidence.
        std::set<std::string> distinct;
        for (const auto& [c, el] : sper) {
          for (const auto& [i, v] : el) distinct.insert(v.dump());
        }
        if (shape && s.support > 0 && distinct.size() >= 2) consider(s);
      }
      // A constant: the same value everywhere, in at least three cases.
      {
        Source s;
        s.kind = "constant";
        s.of = of;
        bool first = true, all_same = true;
        for (const auto& [c, elems] : per) {
          for (const auto& [i, v] : elems) {
            if (first) s.value = v, first = false;
            else if (v != s.value) all_same = false;
          }
        }
        if (all_same && of >= 3) {
          s.support = of;
          consider(s);
        }
      }
      ojson f = ojson::object();
      f["path"] = tp;
      ojson src = ojson::object();
      src["kind"] = best.kind;
      if (!best.from.empty() && best.kind != "constant" && best.kind != "unknown") src["from"] = best.from;
      if (best.kind == "template") src["text"] = best.prefix + "{" + best.from + "}" + best.suffix;
      if (best.kind == "constant") src["value"] = ojson::parse(best.value.dump());
      if (best.converted) src["conversion"] = "number read from text (or the other way)";
      f["source"] = src;
      f["support"] = std::to_string(best.support) + " of " + std::to_string(of) + " " + case_resource;
      if (!best.contradicted.empty() && best.kind != "unknown") f["contradicted_by"] = best.contradicted;
      const std::string where_txt = op + " → " + tp;
      if (best.kind == "unknown") {
        double x = 0;
        const bool numeric = per.begin()->second.size() && as_number(per.begin()->second.begin()->second, x);
        questions.push_back({{"about", where_txt},
                             {"question", std::string("where does this value come from? No case field, earlier result or "
                                                      "constant explains it") +
                                              (numeric ? " (numbers are never inferred from patterns: answer, or copy a "
                                                         "tested function from the store)" : "")}});
      } else if (best.support < of) {
        questions.push_back({{"about", where_txt},
                             {"question", "the best source (" + best.kind + (best.from.empty() ? "" : " of " + best.from) +
                                              ") holds in " + std::to_string(best.support) + " of " + std::to_string(of) +
                                              " " + case_resource + ": what decides the others?"}});
      } else if (best.kind == "constant" && id_like(tp, best.value)) {
        questions.push_back({{"about", where_txt},
                             {"question", "always the record id " + best.value.dump() + " in " + system +
                                              ": a setting? A replacement should find it by a stable key (its name or code) "
                                              "rather than copy an id that differs between installations"}});
      }
      fields.push_back(f);
    }
    ojson s = ojson::object();
    s["n"] = k + 1;
    s["system"] = system;
    s["operation"] = op;
    s["label"] = main_path[k];
    std::string access = "write";
    if (is_rpc) {
      const std::string meth = op.substr(op.rfind('.') + 1);
      if (meth.starts_with("search") || meth == "read" || meth == "search_count") access = "read";
    } else if (op.starts_with("GET ")) {
      access = "read";
    }
    s["access"] = access;
    s["fields"] = fields;
    steps.push_back(s);
  }

  // Searches whose "nothing found" was never seen (a create's result always exists; a search's may not).
  for (const auto& st : steps) {
    for (const auto& f : st["fields"]) {
      if (f["source"]["kind"] == "lookup") {
        const std::string from = f["source"]["from"].get<std::string>();
        const long long src_step = std::stoll(from.substr(4, from.find('.') - 4));
        if (steps[static_cast<std::size_t>(src_step - 1)]["access"] != "read") continue;
        questions.push_back({{"about", st["operation"].get<std::string>() + " → " + f["path"].get<std::string>()},
                             {"question", "it uses " + from + "; that lookup always found something in the recordings. "
                                          "When it finds nothing: create one, skip, or stop and alert?"}});
      }
    }
  }

  // The trigger: what the old component ran on, and the step its work follows in the workflow.
  std::map<std::string, long long> before;
  for (const auto& v : m["workflows"]["variants"]) {
    const auto& st = v["steps"];
    for (std::size_t i = 0; i < st.size(); ++i) {
      bool ours = false;
      for (const auto& t : targets) ours = ours || st[i].get<std::string>().starts_with(t + ": ");
      if (ours) {
        if (i > 0) before[st[i - 1].get<std::string>()] += v["cases"].get<long long>();
        break;
      }
    }
  }
  std::string after;
  long long after_n = 0;
  for (const auto& [s, n] : before) {
    if (n > after_n) after = s, after_n = n;
  }
  ojson trigger = ojson::object();
  trigger["old"] = old_trigger;
  if (!events.empty()) {
    std::string field;
    long long n = 0;
    for (const auto& [p, k] : event_case_field) {
      if (k > n) field = p, n = k;
    }
    trigger["observed_event"] = {{"method", "POST"}, {"path", inbound.front().raw_path}, {"case_id_at", field},
                                 {"events", static_cast<long long>(events.size())}};
  }
  if (!unlinked.empty()) {
    ojson polls = ojson::object();
    for (const auto& [l, n] : unlinked) polls[l] = n;
    trigger["old_found_work_by"] = polls;
  }
  if (!after.empty()) {
    trigger["work_follows"] = after;
    trigger["follows_in"] = after_n;
    trigger["suggestion"] = "run on the event behind \"" + after + "\" instead of " + old_trigger +
                            ": the work can start as soon as it happens";
    questions.push_back({{"about", "trigger"},
                         {"question", "start the replacement on the event behind \"" + after + "\" (seen before this "
                                      "component's work in " + std::to_string(after_n) + " " + case_resource +
                                      ") instead of " + old_trigger + "?"}});
  }

  // The platform standards each write needs, and the checks the old component already made.
  ojson standards = ojson::array();
  for (const auto& st : steps) {
    if (st["access"] != "write") continue;
    std::string key;
    for (const auto& f : st["fields"]) {
      if (f["source"]["kind"] == "template" && f["source"]["from"] == singular + ".id") key = f["path"].get<std::string>();
    }
    std::string checked_by;
    for (const auto& r : steps) {
      if (r["n"] >= st["n"] || r["access"] != "read" || r["system"] != st["system"]) continue;
      for (const auto& f : r["fields"]) {
        if (!key.empty() && f["source"]["kind"] == "template" && f["source"]["from"] == singular + ".id") {
          checked_by = "step " + std::to_string(r["n"].get<long long>());
        }
      }
    }
    std::string text_s = "step " + std::to_string(st["n"].get<long long>()) + " (" + st["label"].get<std::string>() +
                         "): a transaction and an audit entry; idempotent under the trigger's key";
    if (!key.empty()) {
      text_s += "; one per " + singular + " by " + key + (checked_by.empty() ? " (check first)" : " (the old component checks first with " + checked_by + ")");
    } else {
      text_s += "; check first before writing (the recordings show no natural key: confirm one)";
    }
    standards.push_back(text_s);
  }

  // Preconditions: the case's status when the work starts, if it was the same in every case (the
  // old component only ever started on cases in that state; a replacement woken by an event must
  // wait for it).
  ojson preconditions = ojson::array();
  {
    std::map<std::string, std::size_t> seen;
    for (const auto& c : main_cases) {
      const json snap_c = snapshot_at(c, per_case[c][0]->t);
      if (snap_c.contains("status") && snap_c["status"].is_string()) seen[snap_c["status"].get<std::string>()]++;
    }
    if (seen.size() == 1 && seen.begin()->second == main_cases.size()) {
      preconditions.push_back({{"field", singular + ".status"}, {"value", seen.begin()->first},
                               {"support", std::to_string(main_cases.size()) + " of " + std::to_string(main_cases.size()) + " " + case_resource},
                               {"meaning", "the work only ever started on a " + singular + " in this state"}});
    }
  }

  // The case's lifecycle: its statuses in the order they were seen to follow each other.
  ojson lifecycle = ojson::array();
  {
    std::map<std::string, std::map<std::string, long long>> next;  // status -> following status -> cases
    std::set<std::string> all;
    for (auto& [id, ups] : updates) {
      std::string prev;
      for (const auto& [t, v] : ups) {
        if (!v.is_object() || !v.contains("status") || !v["status"].is_string()) continue;
        const std::string st = v["status"].get<std::string>();
        all.insert(st);
        if (!prev.empty() && st != prev) next[prev][st]++;
        prev = st;
      }
    }
    std::map<std::string, long long> indeg;
    for (const auto& st : all) indeg[st] = 0;
    for (const auto& [a, bs] : next) {
      for (const auto& [b, n] : bs) {
        if (!next.count(b) || !next.at(b).count(a) || next.at(b).at(a) < n) indeg[b]++;  // a back-and-forth counts its main way
      }
    }
    std::set<std::string> done;
    while (done.size() < all.size()) {
      std::string pick;
      for (const auto& [st, d] : indeg) {
        if (!done.count(st) && d == 0) { pick = st; break; }
      }
      if (pick.empty()) break;  // a cycle: stop with what's ordered
      done.insert(pick);
      lifecycle.push_back(pick);
      if (next.count(pick)) {
        for (const auto& [b, n] : next[pick]) {
          if (!next.count(b) || !next.at(b).count(pick) || next.at(b).at(pick) < n) indeg[b]--;
        }
      }
    }
  }

  ojson basis = ojson::object();
  for (const auto& [b, n] : link_basis) basis[b] = n;
  ojson plan = ojson::object();
  plan["plan_version"] = "0.1";
  plan["target"] = target_name;
  if (targets.size() > 1) plan["replaces"] = targets;
  plan["case"] = case_name;
  plan["cases"] = per_case.size();
  plan["cases_on_main_path"] = main_cases.size();
  plan["calls_tied_to_cases_by"] = basis;
  plan["trigger"] = trigger;
  plan["preconditions"] = preconditions;
  plan["lifecycle"] = lifecycle;
  plan["steps"] = steps;
  plan["standards"] = standards;
  plan["questions"] = questions;
  plan["approval"] = "two people approve a plan before code is generated from it (docs/plans/generator.md)";
  if (cases_out) {
    auto rec_json = [](const Rec& e) {
      ojson j = ojson::object();
      j["t"] = e.t;
      j["system"] = e.tool;
      j["op"] = e.op;
      j["label"] = e.label;
      j["path"] = e.raw_path;
      j["rpc"] = e.rpc;
      j["values"] = ojson::parse(e.values.dump());
      j["result"] = ojson::parse(e.resp.dump());
      return j;
    };
    ojson cases = ojson::array();
    for (const auto& c : main_cases) {
      const double start = per_case[c][0]->t;
      ojson cj = ojson::object();
      cj["id"] = c;
      cj["start"] = start;
      cj["state"] = ojson::parse(snapshot_at(c, start).dump());  // as known strictly before the old component's first step
      // The triggering event: the latest typed event recorded for this case before its work started.
      const Rec* ev = nullptr;
      for (const auto& e : typed_events) {
        Flat f;
        flatten(e.values, "", f);
        bool mine = false;
        for (const auto& [p, v] : f) {
          const std::string last = p.substr(p.find_last_of(".]") == std::string::npos ? 0 : p.find_last_of(".]") + 1);
          mine = mine || ((last == singular + "_id" || last == singular) && id_text(v) == c);
        }
        if (mine && e.t <= start && (!ev || e.t > ev->t)) ev = &e;
      }
      cj["event"] = ev ? ojson::parse(ev->values.dump()) : ojson();
      ojson calls = ojson::array();
      for (const auto& e : target) {
        if (e.case_id == c) calls.push_back(rec_json(e));
      }
      cj["old_calls"] = calls;
      cases.push_back(cj);
    }
    ojson reads = ojson::array();
    for (const auto& e : all_reads) reads.push_back(rec_json(e));
    (*cases_out)["target"] = target_name;
    (*cases_out)["case"] = case_name;
    (*cases_out)["cases"] = cases;
    (*cases_out)["reads"] = reads;
  }
  return plan;
}

std::string plan_markdown(const ojson& p) {
  std::ostringstream s;
  s << "# Service plan: replacing `" << p["target"].get<std::string>() << "`\n\n";
  s << "From " << p["cases"].dump() << " " << p["case"].get<std::string>() << " in the recordings; "
    << p["cases_on_main_path"].dump() << " follow the main path. Nothing here is invented: every source below is "
    << "evidence, with how many cases support it, and every gap is a question.\n\n";
  const auto& t = p["trigger"];
  s << "**Trigger.** Old: " << t["old"].get<std::string>() << ".";
  if (t.contains("work_follows")) s << " The work follows \"" << t["work_follows"].get<std::string>() << "\".";
  for (const auto& pc : p["preconditions"]) {
    s << " It starts only when `" << pc["field"].get<std::string>() << "` is `" << pc["value"].get<std::string>() << "` ("
      << pc["support"].get<std::string>() << ").";
  }
  s << "\n\n## Steps\n";
  for (const auto& st : p["steps"]) {
    s << "\n### " << st["n"].dump() << ". " << st["label"].get<std::string>() << " (" << st["system"].get<std::string>() << ", "
      << st["access"].get<std::string>() << ")\n\n| Field | Comes from | Seen in |\n|---|---|---|\n";
    for (const auto& f : st["fields"]) {
      const auto& src = f["source"];
      std::string from = src["kind"].get<std::string>();
      if (src.contains("text")) from = "pattern `" + src["text"].get<std::string>() + "`";
      else if (src.contains("from")) from += " of `" + src["from"].get<std::string>() + "`";
      else if (src.contains("value")) from += " `" + src["value"].dump() + "`";
      s << "| `" << f["path"].get<std::string>() << "` | " << from << " | " << f["support"].get<std::string>() << " |\n";
    }
  }
  s << "\n## Platform standards\n\n";
  for (const auto& x : p["standards"]) s << "- " << x.get<std::string>() << "\n";
  s << "\n## Questions for a person\n\n";
  for (const auto& q : p["questions"]) s << "- **" << q["about"].get<std::string>() << ":** " << q["question"].get<std::string>() << "\n";
  s << "\n" << p["approval"].get<std::string>() << ".\n";
  return s.str();
}

}  // namespace optum
