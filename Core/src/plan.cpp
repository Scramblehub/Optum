#include "optum/plan.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <regex>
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
  json query;   // HTTP query parameters, nested (where[0][value] -> where[0].value)
  json raw_query;  // as recorded
  json headers;    // the request's own x- headers (not credentials, not the recorder's)
  std::string case_id;
  std::string program;  // the script that made the call, where the kernel observer recorded it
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
  if (at(at(r, "process"), "program").is_string()) e.program = r["process"]["program"].get<std::string>();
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
  } else if (const auto env = enveloped_call(r); env && env->soap) {
    // SOAP: the operation inside the envelope, its fields as values (as infer reads it), so a step
    // has fields to copy; the generator calls it by operation ("POST /OrderService (SOAP CreateOrder)").
    e.values = env->request;
    e.resp = env->response;
    e.op = e.method + " " + e.path_t + " (SOAP " + env->operation + ")";
    e.label = e.op;
  } else {
    e.values = body;
    e.resp = at(at(r, "response"), "body");
    if (at(r, "query").is_object() && !r["query"].empty()) e.raw_query = r["query"];
    const json& hs = at(at(r, "request"), "headers");
    if (hs.is_object()) {
      for (const auto& [k, v] : hs.items()) {
        std::string lk = k;
        for (auto& c : lk) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lk.starts_with("x-") && !lk.starts_with("x-optum") && !lk.starts_with("x-forwarded") && lk != "x-request-id" &&
            v.is_string() && v.get_ref<const std::string&>().find("redacted") == std::string::npos) {
          e.headers[lk] = v;
        }
      }
    }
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
  bool normalised = false;  // a copy trimmed and lower-cased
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

// --------------------------------------------------------------------------------- record shapes
//
// Case records come in the shapes common APIs answer with (docs/plans/generator.md, "Case kinds"):
// a record is an object with its id under "id", "Id" or "ID"; a row of the form
// {"id": 1, "fields": {...}} is its fields (with the id); a list is a top-level array, or an array
// wrapped in an object under one of "list", "records", "data", "items" or "results" (with paging
// beside it).

constexpr std::array<const char*, 3> kIdKeys = {"id", "Id", "ID"};
constexpr std::array<const char*, 5> kListKeys = {"list", "records", "data", "items", "results"};

// A record's id as text: a whole number, or a token (a CRM's "6b01e6c1...", a "ch_..."): no spaces.
std::string rec_id_text(const json& v) {
  if (v.is_number_integer()) return std::to_string(v.get<long long>());
  if (!v.is_string()) return "";
  const auto& s = v.get_ref<const std::string&>();
  if (s.empty() || s.size() > 64 || std::any_of(s.begin(), s.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); })) return "";
  return s;
}

// The key a record keeps its id under, or "" if it has none.
std::string id_key_of(const json& x) {
  if (!x.is_object()) return "";
  for (const char* k : kIdKeys) {
    if (x.contains(k) && !rec_id_text(x[k]).empty()) return k;
  }
  return "";
}

std::string record_id(const json& x) {
  const std::string k = id_key_of(x);
  return k.empty() ? "" : rec_id_text(x[k]);
}

// A row's fields are the record ({"id": 1, "fields": {...}} -> {...fields, "id": 1}).
json record_body(const json& x) {
  if (!x.is_object() || !x.contains("fields") || !x["fields"].is_object() || id_key_of(x).empty()) return x;
  json out = x["fields"];
  const std::string k = id_key_of(x);
  if (!out.contains(k)) out[k] = x[k];
  return out;
}

// The list a body holds: itself if an array, or the array wrapped under a list key.
const json* list_in(const json& body) {
  if (body.is_array()) return &body;
  if (!body.is_object()) return nullptr;
  for (const char* k : kListKeys) {
    if (body.contains(k) && body[k].is_array()) return &body[k];
  }
  return nullptr;
}

// The records a body holds: one record (an object with an id), or a list's objects.
std::vector<json> records_in(const json& body) {
  std::vector<json> out;
  if (body.is_object() && !id_key_of(body).empty()) {
    out.push_back(record_body(body));
    return out;
  }
  if (const json* l = list_in(body)) {
    for (const auto& x : *l) {
      if (x.is_object()) out.push_back(record_body(x));
    }
  }
  return out;
}

// Whether a read found anything: a count above zero, a non-empty list (bare or wrapped), a
// "total"/"count" above zero beside it, or any other non-empty value.
bool found_any(const json& r) {
  if (r.is_null()) return false;
  if (r.is_boolean()) return r.get<bool>();
  if (r.is_number()) return r.get<double>() != 0;
  if (r.is_string()) return !r.get_ref<const std::string&>().empty();
  if (r.is_object()) {
    for (const char* k : {"total", "count"}) {
      if (r.contains(k) && r[k].is_number()) return r[k].get<double>() > 0;
    }
    if (const json* l = list_in(r)) return !l->empty();
  }
  return !r.empty();
}

// Query parameters with bracketed keys (where[0][value]=x, the convention of PHP and many REST
// APIs) as the structure they spell ({"where": [{"value": "x"}]}); other keys as they are.
json nest_query(const json& flat) {
  json out = json::object();
  if (!flat.is_object()) return out;
  for (const auto& [key, v] : flat.items()) {
    const auto open = key.find('[');
    if (open == std::string::npos || open == 0 || key.back() != ']') {
      out[key] = v;
      continue;
    }
    std::vector<std::string> parts = {key.substr(0, open)};
    bool ok = true;
    for (std::size_t i = open; i < key.size();) {
      const auto close = key.find(']', i);
      if (key[i] != '[' || close == std::string::npos) {
        ok = false;
        break;
      }
      parts.push_back(key.substr(i + 1, close - i - 1));
      i = close + 1;
    }
    json probe = out;  // built on a copy: a key that clashes with another stays as it was
    json* cur = &probe;
    for (std::size_t i = 0; ok && i < parts.size(); ++i) {
      const std::string& p = parts[i];
      const bool index = i > 0 && !p.empty() && p.size() <= 2 &&
                         std::all_of(p.begin(), p.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
      if (index) {
        if (cur->is_null()) *cur = json::array();
        if (!cur->is_array()) {
          ok = false;
          break;
        }
        const std::size_t n = std::stoul(p);
        while (cur->size() <= n) cur->push_back(nullptr);
        cur = &(*cur)[n];
      } else {
        if (cur->is_null()) *cur = json::object();
        if (!cur->is_object()) {
          ok = false;
          break;
        }
        cur = &(*cur)[p];
      }
    }
    if (ok && cur->is_null()) {
      *cur = v;
      out = std::move(probe);
    } else {
      out[key] = v;
    }
  }
  return out;
}

// Text as trimming and lower-casing gives it (an email normalised before it is used).
std::string norm_text(const std::string& s) {
  const auto b = s.find_first_not_of(" \t\r\n"), e = s.find_last_not_of(" \t\r\n");
  std::string out = b == std::string::npos ? "" : s.substr(b, e - b + 1);
  for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool is_read_rec(const Rec& e) {
  return e.rpc ? (e.rmethod.starts_with("search") || e.rmethod == "read" || e.rmethod == "search_count") : e.method == "GET";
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
  std::set<std::string> target_ops;  // "system|operation"
  std::map<std::string, std::string> op_resource;  // "system|operation" -> the model's resource for it
  for (const auto* c : comps) {
    for (const auto& o : (*c)["operations"]) {
      const std::string key = o["system"].get<std::string>() + "|" + o["operation"].get<std::string>();
      target_ops.insert(key);
      if (o.contains("resource") && o["resource"].is_string()) op_resource[key] = o["resource"].get<std::string>();
    }
  }
  // The workflow the target works in: of the model's kinds of case, the first (the most records)
  // where one of the targets acted; else the main one (a model from before kinds: its one workflow).
  const ojson* workflow = m.contains("workflows") ? &m["workflows"] : nullptr;
  if (m.contains("case_kinds") && m["case_kinds"].is_array()) {
    for (const auto& k : m["case_kinds"]) {
      bool acts = false;
      const ojson by_actor = k.contains("by_actor") ? k["by_actor"] : ojson::object();
      for (const auto& [actor, _] : by_actor.items())
        for (const auto& t : targets) acts = acts || actor == t || actor.starts_with(t + " or ") || actor.ends_with(" or " + t) ||
                                               actor.find(" or " + t + " or ") != std::string::npos;
      if (acts) {
        workflow = &k;
        break;
      }
    }
  }
  const std::string workflow_case =
      workflow && workflow->contains("case") && (*workflow)["case"].is_string() ? (*workflow)["case"].get<std::string>() : "";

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
  {
    std::ifstream din(in.deployment);
    io.deployment = json::parse(din, nullptr, false);
    if (io.deployment.is_discarded()) {  // named but unreadable would withhold nothing: refused
      if (!in.deployment.empty()) throw IrError(in.deployment.string() + ": the deployment isn't readable JSON (its terms decide what is observed)");
      io.deployment = nullptr;
    }
  }
  const auto by_tool = load_recordings(io);
  std::vector<Rec> recorded;
  for (const auto& [tool, recs] : by_tool) {
    for (const auto& r : recs) {
      recorded.push_back(parse(tool, r));
      recorded.back().query = nest_query(recorded.back().raw_query);
    }
  }
  // The component a script is ("/app/crm_sync.py" is py:crm_sync): its file's name, without the
  // extension, against each component's name, without its kind ("py:") or extension.
  std::map<std::string, std::string> component_by_stem;
  auto stem = [](std::string x) {
    if (x.starts_with("-m ")) x = x.substr(3), std::replace(x.begin(), x.end(), '.', '/');
    x = x.substr(x.find_last_of('/') == std::string::npos ? 0 : x.find_last_of('/') + 1);
    return x.substr(0, x.find('.'));
  };
  for (const auto& comp : m.value("components", ojson::array())) {
    const std::string id = comp.value("id", "");
    const auto colon = id.find(':');
    if (colon != std::string::npos) component_by_stem[stem(id.substr(colon + 1))] = id;
  }
  auto program_component = [&](const Rec& e) -> std::string {
    if (e.program.empty()) return "";
    const auto it = component_by_stem.find(stem(e.program));
    return it == component_by_stem.end() ? "" : it->second;
  };
  // A call is the target's when its client runs the target and it is one of the target's operations;
  // and, where the observer recorded the script that made it, when that script is the target.
  auto is_target = [&](const Rec& e) {
    if (!clients.count(e.client) || !target_ops.count(e.tool + "|" + e.op)) return false;
    const std::string pc = program_component(e);
    return pc.empty() || std::find(targets.begin(), targets.end(), pc) != targets.end();
  };

  // Other components run by the same client that make some of the same operations: the recordings
  // can't tell their calls from the target's (a client is a machine or container, not a program).
  // Said, and asked, never silently mixed in. Telling them apart takes a client per component, or
  // the kernel observer's process for each call.
  ojson sharing = ojson::object();
  const json no_runs = json::object();
  const json& runs = dep.contains("runs") ? dep["runs"] : no_runs;
  for (const auto& comp : m.value("components", ojson::array())) {
    const std::string id = comp.value("id", "");
    if (std::find(targets.begin(), targets.end(), id) != targets.end()) continue;
    bool same_client = false;
    for (const auto& [client, pats] : runs.items()) {
      if (!clients.count(client)) continue;
      for (const auto& pt : pats) {
        const std::string pat = pt.get<std::string>();
        same_client = same_client || (!pat.empty() && pat.back() == '*' ? id.starts_with(pat.substr(0, pat.size() - 1)) : pat == id);
      }
    }
    if (!same_client) continue;
    ojson both = ojson::array();
    for (const auto& o : comp.value("operations", ojson::array()))
      if (target_ops.count(o["system"].get<std::string>() + "|" + o["operation"].get<std::string>()))
        both.push_back(o["system"].get<std::string>() + " " + o["operation"].get<std::string>());
    if (!both.empty()) sharing[id] = both;
  }
  // Every call by the target's client in its operations names the script that made it: the calls are
  // told apart by process, so sharing a client is no question.
  bool by_process = false;
  {
    long long candidates = 0, named = 0;
    for (const auto& e : recorded)
      if (clients.count(e.client) && target_ops.count(e.tool + "|" + e.op)) ++candidates, named += program_component(e).empty() ? 0 : 1;
    by_process = candidates > 0 && named == candidates;
  }

  // The kind of case: what one unit of the target's work is about (docs/plans/generator.md, "Case
  // kinds"). Named with --case, or chosen by evidence: of the record collections the target itself
  // reads (over HTTP), the one whose records' unique values (an email, a name) turn up in the
  // target's later calls, for the most records. Without such evidence, the model's workflow case.
  std::string case_name, case_by, case_why, many_t;
  std::set<std::string> collections;  // the concrete collections the target read (one table, not every table)
  ojson case_candidates = ojson::array();
  {
    struct Cand {
      std::string system, op, resource;
      std::set<std::string> evidenced, records;
      std::set<std::string> raw_paths;
    };
    std::map<std::string, Cand> cands;  // "system|op"
    for (const auto& e : recorded) {
      if (e.rpc || e.method != "GET" || !is_target(e)) continue;
      const auto res = op_resource.find(e.tool + "|" + e.op);
      if (res == op_resource.end()) continue;
      auto& c = cands[e.tool + "|" + e.op];
      c.system = e.tool, c.op = e.op, c.resource = res->second;
      c.raw_paths.insert(e.path_t.ends_with("/{}") ? e.raw_path.substr(0, e.raw_path.rfind('/')) : e.raw_path);
    }
    for (auto& [key, c] : cands) {
      // Each record's values that no other record of the collection has (the id itself aside: an id
      // used later is a lookup's result, not evidence of what the work is about).
      std::map<std::string, std::set<std::string>> owner;  // normalised value -> records
      std::vector<std::pair<double, std::set<std::string>>> reads;  // when, which records
      for (const auto& e : recorded) {
        if (e.tool != c.system || e.op != c.op || !is_target(e)) continue;
        std::set<std::string> ids;
        for (const auto& rec : records_in(e.resp)) {
          const std::string id = record_id(rec);
          if (id.empty()) continue;
          ids.insert(id);
          c.records.insert(id);
          Flat f;
          flatten(rec, "", f);
          for (const auto& [p, v] : f) {
            if (!v.is_string() || p == id_key_of(rec)) continue;
            const std::string s = norm_text(v.get<std::string>());
            if (s.size() >= 5 && id_text(v).empty() && s != id) owner[s].insert(id);
          }
        }
        reads.emplace_back(e.t, std::move(ids));
      }
      for (const auto& f : recorded) {
        if (!is_target(f) || (f.tool == c.system && f.op == c.op)) continue;
        Flat ff;
        flatten(f.values, "", ff);
        flatten(f.query, "", ff);
        for (const auto& [p, v] : ff) {
          if (!v.is_string()) continue;
          const auto o = owner.find(norm_text(v.get<std::string>()));
          if (o == owner.end() || o->second.size() != 1) continue;
          const std::string& id = *o->second.begin();
          for (const auto& [rt, ids] : reads) {
            if (ids.count(id) && f.t > rt && f.t <= rt + 3600) {
              c.evidenced.insert(id);
              break;
            }
          }
        }
      }
    }
    const Cand* best = nullptr;
    for (const auto& [key, c] : cands) {
      const std::string name = c.system + " " + c.resource;
      case_candidates.push_back({{"case", name}, {"read_by", c.op}, {"records", c.records.size()}, {"tied_by_their_values", c.evidenced.size()}});
      if (c.evidenced.empty()) continue;
      if (!best || c.evidenced.size() > best->evidenced.size() ||
          (c.evidenced.size() == best->evidenced.size() && name == workflow_case && best->system + " " + best->resource != workflow_case)) {
        best = &c;
      }
    }
    auto use = [&](const Cand& c) {
      many_t = c.op.substr(c.op.find(' ') + 1);
      if (many_t.ends_with("/{}")) many_t.resize(many_t.size() - 3);
      collections = c.raw_paths;
    };
    if (!in.case_kind.empty()) {
      case_name = in.case_kind;
      case_by = "named";
      case_why = "named by the person asking (--case)";
      for (const auto& [key, c] : cands) {
        if (c.system + " " + c.resource == case_name) use(c);
      }
    } else if (best) {
      case_name = best->system + " " + best->resource;
      case_by = "evidence";
      case_why = "the target reads " + case_name + " (" + best->op + ") and the values of " + std::to_string(best->evidenced.size()) +
                 " of the " + std::to_string(best->records.size()) + " it read turn up in its later calls" +
                 (case_name == workflow_case ? " (also the model's workflow case)" : "");
      use(*best);
    } else if (!workflow_case.empty()) {
      case_name = workflow_case;
      case_by = "workflow";
      case_why = "the model's workflow case: no collection the target reads has records whose values turn up in its later calls";
    } else {
      throw IrError("plan-service: no case kind: the model has no workflow (run optum model with --recordings) and the target reads "
                    "no records whose values its later calls use; name one with --case \"SYSTEM RESOURCE\"");
    }
    if (case_name.find(' ') == std::string::npos) throw IrError("plan-service: a case kind is \"SYSTEM RESOURCE\", e.g. \"forms records\"");
  }
  const std::string case_system = case_name.substr(0, case_name.find(' '));
  const std::string case_resource = case_name.substr(case_name.find(' ') + 1);
  std::string singular = case_resource;
  if (singular.size() > 1 && singular.back() == 's') singular.pop_back();

  // Case snapshots: every record of the case's kind, assembled from all traffic to its collection.
  std::map<std::string, json> snap;  // every case record's final state (which cases exist, unique values)
  std::map<std::string, std::vector<std::pair<double, json>>> updates;  // case -> (time, what was seen)
  std::map<std::string, long long> id_keys;  // where records keep their ids -> how often
  std::vector<Rec> target, inbound, all_reads, typed_events;
  const std::string one = "/" + case_resource + "/{}", many = "/" + case_resource;
  // 1: a call to one case record (its id last in the path); 2: to the collection; 0: neither.
  auto case_call = [&](const Rec& e) {
    if (e.rpc || e.tool != case_system) return 0;
    if (!many_t.empty()) {
      if (e.path_t == many_t + "/{}" && (collections.empty() || collections.count(e.raw_path.substr(0, e.raw_path.rfind('/'))))) return 1;
      if (e.path_t == many_t && (collections.empty() || collections.count(e.raw_path))) return 2;
      return 0;
    }
    return e.path_t.ends_with(one) ? 1 : e.path_t.ends_with(many) ? 2 : 0;
  };
  auto saw = [&](const std::string& id, double t, const json& v) {
    if (!v.is_object()) return;
    merge_into(snap[id], v);
    updates[id].emplace_back(t, v);
  };
  for (auto& e : recorded) {
    const int cc = case_call(e);
    if (cc == 1) {
      const std::string id = e.raw_path.substr(e.raw_path.rfind('/') + 1);
      saw(id, e.t, record_body(e.values));
      saw(id, e.t, record_body(e.resp));
    } else if (cc == 2) {
      const auto got = records_in(e.resp);
      // Records created in bulk: the n-th record sent is the n-th id returned.
      const json* sent = e.method == "GET" ? nullptr : list_in(e.values);
      if (sent && sent->size() == got.size()) {
        for (std::size_t i = 0; i < got.size(); ++i) {
          if (!record_id(got[i]).empty() && (*sent)[i].is_object() && record_id((*sent)[i]).empty()) saw(record_id(got[i]), e.t, record_body((*sent)[i]));
        }
      }
      for (const auto& x : got) {
        if (!record_id(x).empty()) saw(record_id(x), e.t, x), id_keys[id_key_of(x)]++;
      }
    }
    if (clients.count(e.tool) && e.method == "POST" && e.values.is_object()) inbound.push_back(e);  // events it received
    if (cases_out) {
      if (is_read_rec(e)) all_reads.push_back(e);
      if (e.method == "POST" && e.values.is_object() && e.values.contains("type") && e.values["type"].is_string()) typed_events.push_back(e);
    }
    if (is_target(e)) target.push_back(std::move(e));
  }
  recorded.clear();
  std::stable_sort(target.begin(), target.end(), [](const Rec& a, const Rec& b) { return a.t < b.t; });
  std::map<std::string, double> first_seen;
  for (auto& [id, ups] : updates) {
    std::stable_sort(ups.begin(), ups.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (!ups.empty()) first_seen[id] = ups.front().first;
  }
  std::string id_field = "id";  // where the case's records keep their ids
  {
    long long most = 0;
    for (const auto& [k, n] : id_keys) {
      if (n > most) id_field = k, most = n;
    }
  }
  // A case record as it was known strictly before time t (a step never sees what it, or a later step, wrote).
  auto snapshot_at = [&](const std::string& id, double t) {
    json out = json::object();
    for (const auto& [ut, v] : updates[id]) {
      if (ut >= t) break;
      merge_into(out, v);
    }
    return out;
  };

  // Values unique to one case (a customer's email): evidence that a call is about that case. Exact
  // first; failing that, the same text trimmed and lower-cased (an email normalised before use).
  std::map<std::string, std::set<std::string>> where, where_norm;
  for (const auto& [id, obj] : snap) {
    Flat f;
    flatten(obj, "", f);
    for (const auto& [p, v] : f) {
      if (v.is_string() && v.get_ref<const std::string&>().size() >= 5 && id_text(v).empty()) {
        where[v.get<std::string>()].insert(id);
        where_norm[norm_text(v.get<std::string>())].insert(id);
      }
    }
  }

  // Tie each of the target's calls to its case, by the strongest evidence available.
  std::map<std::string, std::string> linked;  // "model|id" -> case
  std::map<std::string, long long> unlinked;
  std::map<std::string, long long> link_basis;
  std::map<std::string, std::string> made_at;  // "tool|/collection/id" a call made for a case -> the case
  std::vector<Rec> poll_calls;  // copies: target grows below
  for (auto& e : target) {
    if (case_call(e) == 2 && e.method == "GET") {
      // A read of the whole collection is how the work was found, not work on one case.
      unlinked[e.label]++;
      poll_calls.push_back(e);
      poll_calls.back().resp = nullptr;
      continue;
    }
    std::string c, why;
    if (case_call(e) == 1) {
      c = e.raw_path.substr(e.raw_path.rfind('/') + 1);
      why = "its own id";
    }
    if (c.empty() && !e.rpc) {
      // A record an earlier call made for a case, named in this call's path (POST /invoices answered
      // id 901; /invoices/901/lines is that case's): the longest prefix that is such a record.
      for (std::string pre = e.raw_path; !pre.empty(); pre = pre.substr(0, pre.rfind('/'))) {
        const auto it = made_at.find(e.tool + "|" + pre);
        if (it != made_at.end()) {
          c = it->second;
          why = "a record an earlier call made for it, named in the path";
          break;
        }
        if (pre.find('/') == std::string::npos) break;
      }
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
      flatten(e.query, "", f);
      std::set<std::string> by_field, by_value, by_norm, by_text;
      // A value ties a call to a case only once the case exists (a later record can't be what an
      // earlier call was about).
      auto existed = [&](const std::string& id) {
        const auto fs = first_seen.find(id);
        return fs == first_seen.end() || fs->second <= e.t + 1e-6;
      };
      for (const auto& [p, v] : f) {
        const std::string last = p.substr(p.find_last_of(".]") == std::string::npos ? 0 : p.find_last_of(".]") + 1);
        if ((last == singular + "_id" || last == singular) && snap.count(id_text(v))) by_field.insert(id_text(v));
        if (v.is_string()) {
          const auto w = where.find(v.get<std::string>());
          if (w != where.end() && w->second.size() == 1 && existed(*w->second.begin())) by_value.insert(*w->second.begin());
          const auto wn = where_norm.find(norm_text(v.get<std::string>()));
          if (wn != where_norm.end() && wn->second.size() == 1 && existed(*wn->second.begin())) by_norm.insert(*wn->second.begin());
          const auto& s = v.get_ref<const std::string&>();
          if (std::any_of(s.begin(), s.end(), [](char ch) { return std::isalpha(static_cast<unsigned char>(ch)); })) {
            // A number as a word of the text ("order 41"), not digits inside a token ("pii_2d476e152").
            std::string tok;
            bool glued = false;
            for (std::size_t k = 0; k <= s.size(); ++k) {
              if (k < s.size() && std::isdigit(static_cast<unsigned char>(s[k]))) {
                if (tok.empty()) glued = k > 0 && std::isalpha(static_cast<unsigned char>(s[k - 1]));
                tok += s[k];
              } else {
                glued = glued || (k < s.size() && std::isalpha(static_cast<unsigned char>(s[k])));
                if (!tok.empty() && !glued && snap.count(tok) && existed(tok)) by_text.insert(tok);
                tok.clear();
                glued = false;
              }
            }
          }
        }
      }
      if (by_field.size() == 1) c = *by_field.begin(), why = "a field named " + singular + "_id";
      else if (by_value.size() == 1) c = *by_value.begin(), why = "a value only that " + singular + " has";
      else if (by_value.empty() && by_norm.size() == 1) c = *by_norm.begin(), why = "a value only that " + singular + " has (trimmed and lower-cased)";
      else if (by_text.size() == 1) c = *by_text.begin(), why = "text mentioning the " + singular + " (weaker)";
    }
    if (c.empty() || !snap.count(c)) {
      unlinked[e.label]++;
      continue;
    }
    e.case_id = c;
    link_basis[why]++;
    if (e.rpc && e.rmethod == "create" && !id_text(e.resp).empty()) linked[e.model + "|" + id_text(e.resp)] = c;
    if (!e.rpc && e.method == "POST" && e.resp.is_object()) {
      const std::string made = id_text(at(e.resp, "id"));
      if (!made.empty()) made_at.emplace(e.tool + "|" + e.raw_path + "/" + made, c);
    }
  }

  // Calls not yet tied (a customer search for an email several orders share) are tied by how their
  // result is used: the result of the search is the partner a later call sends for that order.
  // A result used for several orders ties the call to each of them.
  std::vector<Rec> shared;
  std::map<std::string, std::set<std::string>> requests_of;  // label -> the distinct requests its untied calls made
  for (const auto& e : target)
    if (e.case_id.empty()) requests_of[e.label].insert(e.values.dump() + "|" + e.query.dump());
  for (const auto& e : target) {
    if (!e.case_id.empty() || case_call(e) == 2) continue;  // the poll found the cases; it isn't a lookup for one
    std::vector<json> results;
    if (e.resp.is_array()) {
      for (const auto& x : e.resp) if (x.is_number_integer()) results.push_back(x);
    } else if (e.resp.is_number_integer()) {
      results.push_back(e.resp);
    }
    if (e.resp.is_object() || e.resp.is_array()) {
      // The ids of the records a lookup answered (items[0].id): a later call sending one as a *_id
      // field used this lookup's result.
      Flat rf;
      flatten(e.resp, "", rf);
      for (const auto& [p, v] : rf) {
        const std::string last = p.substr(p.find_last_of(".]") == std::string::npos ? 0 : p.find_last_of(".]") + 1);
        if ((last == "id" || last == "Id" || last == "ID") && !id_text(v).empty()) results.push_back(v);
      }
    }
    if (results.empty()) continue;
    // The order whose call next uses the result (a search made for one order, reused later for
    // another order of the same customer, belongs to the first). A lookup that asks nothing about
    // any case (the tax named "VAT"), made once and reused for every order of a run, belongs to
    // each order that uses it, until the same lookup is made again.
    // About a case: it asks something that differs from one call to the next (a partner searched by
    // each order's customer), or names a value only cases have. A lookup asking the same each time is not.
    bool about_a_case = requests_of[e.label].size() > 1;
    {
      Flat mine;
      flatten(e.values, "", mine);
      flatten(e.query, "", mine);
      for (const auto& [p, v] : mine) {
        if (v.is_string() && (where.count(v.get<std::string>()) || where_norm.count(norm_text(v.get<std::string>())))) about_a_case = true;
        if (!id_text(v).empty() && snap.count(id_text(v))) about_a_case = true;
      }
    }
    // A lookup about no case serves until it is made again; one about a case keeps the hour's window
    // (n8n runs each node over every item: all the searches first, then all the writes).
    double until = e.t + 3600;
    for (const auto& f : target)
      if (!about_a_case && f.t > e.t && f.label == e.label && f.case_id.empty() && &f != &e) {
        until = std::min(until, f.t);
        break;
      }
    std::set<std::string> users;
    std::map<std::string, double> used_at;  // a lookup about no case: where each case first used it
    double first_use = 1e300;
    for (const auto& f : target) {
      if (f.case_id.empty() || f.t < e.t || f.t > until || &f == &e) continue;
      Flat ff;
      flatten(f.values, "", ff);
      bool uses = false;
      for (const auto& [p, v] : ff) {
        for (const auto& r : results) uses = uses || (v == r && !id_text(v).empty() && p.find("_id") != std::string::npos);
      }
      if (!uses) continue;
      if (!about_a_case) {
        if (users.insert(f.case_id).second) used_at[f.case_id] = f.t;
        continue;
      }
      if (f.t < first_use) first_use = f.t, users.clear();
      if (f.t == first_use) users.insert(f.case_id);
    }
    for (const auto& c : users) {
      Rec copy = e;
      copy.case_id = c;
      // Made once for the run, it is each case's step just before that case first uses it.
      if (!about_a_case && used_at.count(c)) copy.t = std::max(e.t, used_at[c] - 1e-3);
      shared.push_back(std::move(copy));
      link_basis[about_a_case || users.size() == 1 ? "its result is used by a later call for that " + singular
                                                   : "a lookup about no " + singular + " in particular, its result used for each"]++;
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
  std::map<const Rec*, std::vector<const Rec*>> repeats;  // a step's first call -> every call of that run, in order
  for (const auto& e : target) {
    if (e.case_id.empty()) continue;
    auto& v = per_case[e.case_id];
    if (v.empty() || v.back()->label != e.label) v.push_back(&e);
    repeats[v.back()].push_back(&e);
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

  // Branches: a path that is the main path without some of its writes, where the read before each
  // skipped write (on the same system) found something in every case that skipped it and nothing in
  // every case that made it, is the same work with a decision in it ("create the contact only if the
  // search finds none"). Its cases join the main path; the write is made only when the read finds
  // nothing. If the main path is itself such a shorter path of a longer one, the longer is the base.
  std::map<std::string, const Rec*> by_label;
  for (const auto& [c, v] : per_case) {
    for (const Rec* e : v) by_label.emplace(e->label, e);
  }
  auto is_write_label = [&](const std::string& l) { return !is_read_rec(*by_label.at(l)); };
  struct Guard {
    std::size_t step = 0;  // the read before the write that decides it
    std::string field;     // empty: "found nothing"; else a field of its answer...
    json equals;           // ...equal to this in every case that made the write, never where it was skipped
  };
  struct Branch {
    std::vector<std::size_t> removed;   // steps of the long path the short one skips
    std::map<std::size_t, Guard> guard;  // skipped step -> what decides it
  };
  // A field of a read's answer whose value is the same in every case that made the write and that
  // value in none that skipped it ("tier" is "vip" where a discount was made). Shortest path first.
  auto value_rule = [&](const std::vector<const json*>& made, const std::vector<const json*>& skipped) -> std::optional<std::pair<std::string, json>> {
    if (made.empty() || skipped.empty()) return std::nullopt;
    Flat f0;
    flatten(*made[0], "", f0);
    std::stable_sort(f0.begin(), f0.end(), [](const auto& a, const auto& b) { return a.first.size() < b.first.size(); });
    auto value_at = [](const json& r, const std::string& path) -> std::optional<json> {
      Flat f;
      flatten(r, "", f);
      for (const auto& [p, v] : f)
        if (p == path) return v;
      return std::nullopt;
    };
    for (const auto& [path, v] : f0) {
      if (!(v.is_string() || v.is_boolean() || v.is_number_integer())) continue;
      const std::string key = path.substr(path.find_last_of(".]") == std::string::npos ? 0 : path.find_last_of(".]") + 1);
      if (key == "id" || key == "Id" || key == "ID" || key.ends_with("_id") || (key.size() > 2 && key.ends_with("Id"))) continue;  // an id decides nothing
      bool ok = true;
      for (const json* r : made) ok = ok && value_at(*r, path) == std::optional<json>(v);
      for (const json* r : skipped) ok = ok && value_at(*r, path) != std::optional<json>(v);
      if (ok) return std::make_pair(path, v);
    }
    return std::nullopt;
  };
  // How `s` is `l` without some writes, each decided by an earlier read (by what it found).
  auto branch_of = [&](const std::vector<std::string>& l, const std::vector<std::string>& s, const std::vector<std::string>& l_cases,
                       const std::vector<std::string>& s_cases) -> std::optional<Branch> {
    if (s.empty() || s.size() >= l.size()) return std::nullopt;
    Branch b;
    std::size_t j = 0;
    for (std::size_t i = 0; i < l.size(); ++i) {
      if (j < s.size() && l[i] == s[j]) ++j;
      else if (is_write_label(l[i])) b.removed.push_back(i);
      else return std::nullopt;
    }
    if (j != s.size()) return std::nullopt;
    for (const std::size_t r : b.removed) {
      // The deciding read: the nearest earlier read, on the write's own system first, then any.
      // Its rule: it found nothing where the write was made and something where it wasn't (the
      // same system only), or a field of its answer holds one value exactly where the write was made.
      std::optional<Guard> found;
      for (int pass = 0; pass < 2 && !found; ++pass) {
        for (std::size_t k = r; k-- > 0 && !found;) {
          if (std::find(b.removed.begin(), b.removed.end(), k) != b.removed.end() || is_write_label(l[k])) continue;
          const bool same_tool = by_label.at(l[k])->tool == by_label.at(l[r])->tool;
          if ((pass == 0) != same_tool) continue;
          const std::size_t ks = k - static_cast<std::size_t>(std::count_if(b.removed.begin(), b.removed.end(), [&](std::size_t x) { return x < k; }));
          std::vector<const json*> made, skipped;
          for (const auto& c : l_cases) made.push_back(&per_case[c][k]->resp);
          for (const auto& c : s_cases) skipped.push_back(&per_case[c][ks]->resp);
          if (same_tool && std::none_of(made.begin(), made.end(), [](const json* x) { return found_any(*x); }) &&
              std::all_of(skipped.begin(), skipped.end(), [](const json* x) { return found_any(*x); })) {
            found = Guard{k, "", json()};
          } else if (auto rule = value_rule(made, skipped)) {
            found = Guard{k, rule->first, rule->second};
          }
        }
      }
      if (!found) return std::nullopt;
      b.guard[r] = *found;
    }
    return b;
  };
  for (const auto& [labels, cs] : paths) {
    if (labels != main_path && branch_of(labels, main_path, cs, main_cases) && cs.size() * 4 >= main_cases.size()) {
      main_path = labels;  // the longer path is the base (if it is seen often enough to be more than noise)
      main_cases = cs;
      break;
    }
  }
  std::map<std::string, std::vector<const Rec*>> aligned;  // case -> per main-path step, the call (null: skipped)
  for (const auto& c : main_cases) aligned[c] = per_case[c];
  std::map<std::size_t, std::pair<Guard, std::size_t>> only_if;  // step -> (what decides it, cases that skipped it)
  std::map<std::vector<std::string>, Branch> branches;
  for (const auto& [labels, cs] : paths) {
    if (labels == main_path) continue;
    const auto b = branch_of(main_path, labels, main_cases, cs);
    if (!b) continue;
    branches[labels] = *b;
    for (const auto& c : cs) {
      std::vector<const Rec*> v(main_path.size(), nullptr);
      std::size_t j = 0;
      for (std::size_t i = 0; i < main_path.size(); ++i) {
        if (std::find(b->removed.begin(), b->removed.end(), i) == b->removed.end()) v[i] = per_case[c][j++];
      }
      aligned[c] = v;
    }
    for (const auto& [r, g] : b->guard) {
      only_if[r].first = g;
      only_if[r].second += cs.size();
    }
  }
  const std::size_t base_cases = main_cases.size();
  main_cases.clear();
  for (const auto& [c, v] : aligned) main_cases.push_back(c);

  ojson questions = ojson::array();
  if (!sharing.empty() && !by_process) {
    std::string who, ops;
    for (const auto& [id, both] : sharing.items()) {
      who += (who.empty() ? "" : ", ") + id;
      for (const auto& o : both) ops += (ops.find(o.get<std::string>()) == std::string::npos ? std::string(ops.empty() ? "" : ", ") + o.get<std::string>() : "");
    }
    questions.push_back({{"about", "shared client"},
                         {"question", "the same client also runs " + who + ", which make" + (sharing.size() == 1 ? "s" : "") + " " + ops +
                                          " too: the recordings can't tell those calls apart, so this plan may hold another component's work. "
                                          "Confirm the steps are this component's, or record with a client per component (or the kernel "
                                          "observer, which names the process of each call) and plan again."}});
  }
  for (const auto& [labels, cs] : paths) {
    if (labels == main_path) continue;
    std::string seq;
    for (const auto& l : labels) seq += (seq.empty() ? "" : " → ") + l;
    std::string q = std::to_string(cs.size()) + " " + case_resource + " took this path instead. Should the replacement do that too, and when?";
    if (branches.count(labels)) {
      q.clear();
      bool by_value = false;
      for (const auto& [r, g] : branches[labels].guard) {
        const std::string read = "step " + std::to_string(g.step + 1) + " (" + main_path[g.step] + ")";
        const std::string write = "step " + std::to_string(r + 1) + " (" + main_path[r] + ")";
        if (g.field.empty()) {
          q += (q.empty() ? "" : " ") + std::string("In all ") + std::to_string(cs.size()) + " " + case_resource + " on this path, " + read +
               " found something and " + write + " was not made; in all " + std::to_string(base_cases) + " where it found nothing, it was.";
        } else {
          by_value = true;
          q += (q.empty() ? "" : " ") + std::string("In all ") + std::to_string(base_cases) + " " + case_resource + " where " + write +
               " was made, " + read + " answered " + g.field + " = " + g.equals.dump() + "; in all " + std::to_string(cs.size()) +
               " where it wasn't, it answered something else.";
        }
      }
      q += by_value ? " The plan makes those steps only when that answer holds that value: is that the rule?"
                    : " The plan makes those steps only when the read before them finds nothing: is that the rule?";
    }
    questions.push_back({{"about", "path: " + seq},  // the path itself: each one answered on its own
                         {"question", q}});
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
    // A step made more than once in a row for a case is a loop when, in every case, it was made once
    // per item of one list of the case (an invoice line per order line). Repeats no list explains
    // stay one step, and are asked about.
    std::string loop_over;  // the case's list, as a source path ("order.lines"); empty: not a loop
    bool repeated = false;
    std::map<std::string, std::size_t> runs;  // case -> calls in its run
    for (const auto& c : main_cases) {
      const Rec* e = aligned[c][k];
      if (!e) continue;
      runs[c] = repeats.count(e) ? repeats.at(e).size() : 1;
      repeated = repeated || runs[c] > 1;
    }
    if (repeated) {
      std::map<std::string, std::size_t> lists_ok;  // list path -> cases where its length is the run's
      for (const auto& [c, n] : runs) {
        std::function<void(const json&, const std::string&, int)> walk = [&](const json& v, const std::string& path, int depth) {
          if (depth > 4) return;
          if (v.is_array()) {
            if (v.size() == n) lists_ok[path]++;
            return;
          }
          if (v.is_object())
            for (const auto& [key, x] : v.items()) walk(x, path + "." + key, depth + 1);
        };
        walk(snapshot_at(c, aligned[c][k]->t + 1e-6), singular, 0);
      }
      for (const auto& [lp, n] : lists_ok)
        if (n == runs.size() && (loop_over.empty() || lp.size() < loop_over.size())) loop_over = lp;
      if (loop_over.empty()) {
        std::size_t most = 0;
        for (const auto& [c, n] : runs) most = std::max(most, n);
        if (!is_read_rec(*aligned[runs.begin()->first][k]))
          questions.push_back({{"about", "repeats: " + main_path[k]},
                               {"question", "made up to " + std::to_string(most) + " times in a row for one " + singular +
                                                ", and no list of the " + singular + " has that many items in every case: a retry, or once per "
                                                "something the recordings don't show? The plan makes it once."}});
      }
    }
    std::vector<std::tuple<std::string, Flat, Flat, bool, std::vector<long>>> raw;  // case, target values, source values, rpc, each value's item
    for (const auto& c : main_cases) {
      const Rec* first = aligned[c][k];
      if (!first) continue;  // a step this case's branch skipped
      const std::vector<const Rec*> run = loop_over.empty() ? std::vector<const Rec*>{first} : repeats.at(first);
      Flat tf;
      std::vector<long> item;
      for (std::size_t ri = 0; ri < run.size(); ++ri) {
      const Rec* e = run[ri];
      const std::size_t before = tf.size();
      is_rpc = e->rpc;
      system = e->tool;
      op = e->op;
      flatten(e->values, e->rpc ? "args" : "body", tf);
      if (!e->rpc) {
        // The path's own values: the last placeholder is "path.id" (the record acted on), others
        // "path.p1", "path.p2"... in order (a document or table the path names).
        std::vector<std::string> ts, rs;
        std::stringstream tss(e->path_t), rss(e->raw_path);
        for (std::string seg; std::getline(tss, seg, '/');) ts.push_back(seg);
        for (std::string seg; std::getline(rss, seg, '/');) rs.push_back(seg);
        int inner = 0;
        for (std::size_t i = 0; i < ts.size() && ts.size() == rs.size(); ++i) {
          if (ts[i] != "{}") continue;
          if (i + 1 == ts.size()) tf.emplace_back("path.id", json(rs[i]));
          else tf.emplace_back("path.p" + std::to_string(++inner), json(rs[i]));
        }
        flatten(e->query, "query", tf);
        flatten(e->headers, "headers", tf);
      }
      item.resize(tf.size(), loop_over.empty() ? -1 : static_cast<long>(ri));
      (void)before;
      }
      const Rec* e = first;
      Flat sf;
      flatten(snapshot_at(c, e->t), singular, sf);
      const Rec* ev = nullptr;
      for (const auto& [ec, er] : events) {
        if (ec == c && er->t <= per_case[c][0]->t && er->t > per_case[c][0]->t - 3600 && (!ev || er->t > ev->t)) ev = er;
      }
      if (ev) flatten(ev->values, "event", sf);
      for (std::size_t j = 0; j < k; ++j) {
        const Rec* prev = aligned[c][j];
        if (!prev) continue;
        if (prev->resp.is_object() || prev->resp.is_array()) flatten(prev->resp, "step" + std::to_string(j + 1) + ".result", sf);
        else if (!prev->resp.is_null()) sf.emplace_back("step" + std::to_string(j + 1) + ".result", prev->resp);
      }
      raw.emplace_back(c, std::move(tf), std::move(sf), e->rpc, std::move(item));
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
    std::set<std::string> t_lists = data_lists(tfs, is_rpc ? 1 : 0);
    const std::set<std::string> s_lists = data_lists(sfs, 0);
    // A list sent the same, element for element, in every case (a search's domain, [["name", "=",
    // "VAT"], ...]) is a fixed structure, not data: its parts are constants, not items.
    if (tfs.size() >= 3) {
      auto skeleton = [](const std::string& p) {
        std::string k;
        for (std::size_t i = 0; i < p.size();) {
          if (p[i] != '[') { k += p[i++]; continue; }
          k += "[#]";
          i = p.find(']', i) + 1;
        }
        return k;
      };
      for (auto it = t_lists.begin(); it != t_lists.end();) {
        std::optional<Flat> first;
        bool same = true;
        for (const Flat* f : tfs) {
          Flat sub;
          for (const auto& [p, v] : *f)
            if (skeleton(p).starts_with(*it)) sub.emplace_back(p, v);
          if (!first) first = std::move(sub);
          else if (sub != *first) same = false;
          if (!same) break;
        }
        it = same ? t_lists.erase(it) : std::next(it);
      }
    }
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
    for (const auto& [c, tf, sf, rpc, item] : raw) {
      (void)rpc;
      for (std::size_t j = 0; j < tf.size(); ++j) {
        const auto& [p, v] = tf[j];
        const auto [g, i] = gen(p, t_lists);
        targets_v[g][c][item[j] >= 0 ? item[j] : i] = v;  // in a loop, the item the call was made for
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
          return std::tuple<int, std::size_t, int, int, int>(full, x.support, pref, x.normalised ? 0 : 1, own);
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
          // A source outside the list the target is in (the invoice the lines go on, in a loop; the
          // tax a search found, on every invoice line) is the same for every item.
          const bool every_item = sit != sper.end() && sit->second.size() == 1 && sit->second.count(-1) && !elems.count(-1);
          bool ok = sit != sper.end() && (every_item || sit->second.size() == elems.size());
          for (const auto& [i, v] : elems) {
            if (!ok) break;
            const auto vit = sit->second.find(every_item ? -1 : i);
            bool conv = false;
            ok = vit != sit->second.end() && same(v, vit->second, conv);
            s.converted = s.converted || conv;
            // A copy that trims and lower-cases (an email normalised before use): only where the
            // case's text differs and that is all that differs.
            if (!ok && vit != sit->second.end() && v.is_string() && vit->second.is_string() &&
                v.get<std::string>() == norm_text(vit->second.get<std::string>())) {
              ok = true;
              s.normalised = true;
            }
          }
          if (ok) ++s.support;
          else if (s.contradicted.size() < 5) s.contradicted.push_back(c);
        }
        // A source that never varies is no evidence that values flow from it (a field that is always
        // 0 "matches" every 0): only a varying source makes a copy or a lookup. The exception: a record
        // id a lookup answered, sent as an id field (the tax a search found by its name, sent as
        // tax_id). That is how the lookup was tied to the case, and a constant would hide the lookup
        // and copy an id that differs between installations (audit W4).
        std::set<std::string> distinct;
        for (const auto& [c, el] : sper) {
          for (const auto& [i, v] : el) distinct.insert(v.dump());
        }
        auto last_key = [](const std::string& x) { return x.substr(x.find_last_of(".]") == std::string::npos ? 0 : x.find_last_of(".]") + 1); };
        const std::string sk = last_key(sp), tk = last_key(tp);
        // The id: an id field of the answer (items[0].id), or the answer itself when it is bare ids
        // (an RPC search's [3]); sent as an id field, or inside one (Odoo's tax_ids: [[6, 0, [3]]]).
        const bool bare_ids = std::regex_match(sp, std::regex(R"(step\d+\.result(\[\d+\])+)"));  // a search's list, not a count
        bool real_ids = true;  // ids, never 0 (a count's 0 matches every 0 the call sends)
        for (const auto& [c, el] : sper)
          for (const auto& [i, v] : el) real_ids = real_ids && !id_text(v).empty() && id_text(v) != "0";
        const bool id_fed = sp.starts_with("step") && real_ids && (sk == "id" || sk == "Id" || sk == "ID" || bare_ids) &&
                            ((tk.size() > 3 && (tk.ends_with("_id") || tk.ends_with("Id"))) || tp.find("_ids") != std::string::npos ||
                             tp.find("_id.") != std::string::npos || tp.find("_id[") != std::string::npos);
        if (s.support > 0 && (distinct.size() >= 2 || id_fed)) consider(s);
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
      if (best.normalised && (best.kind == "copy" || best.kind == "lookup")) src["normalised"] = "trimmed and lower-cased";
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
    if (!loop_over.empty()) {
      std::size_t calls = 0;
      for (const auto& [c, n] : runs) calls += n;
      s["for_each"] = {{"over", loop_over},
                       {"support", "made once per item of " + loop_over + " in all " + std::to_string(runs.size()) + " " + case_resource +
                                       " (" + std::to_string(calls) + " calls)"}};
    }
    if (only_if.count(k)) {
      const auto& [g, skipped] = only_if.at(k);
      std::size_t made = 0;
      for (const auto& c : main_cases) made += aligned[c][k] ? 1 : 0;
      const std::string gs = std::to_string(g.step + 1);
      if (g.field.empty()) {
        s["only_if"] = {{"step", g.step + 1}, {"found", "nothing"},
                        {"support", "made in " + std::to_string(made) + " " + case_resource + " where step " + gs +
                                        " found nothing; skipped in " + std::to_string(skipped) + " where it found something"}};
      } else {
        s["only_if"] = {{"step", g.step + 1}, {"field", g.field}, {"equals", ojson::parse(g.equals.dump())},
                        {"support", "made in " + std::to_string(made) + " " + case_resource + " where step " + gs + " answered " + g.field +
                                        " = " + g.equals.dump() + "; skipped in " + std::to_string(skipped) + " where it answered otherwise"}};
      }
    }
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
  for (const auto& v : workflow && workflow->contains("variants") ? (*workflow)["variants"] : ojson::array()) {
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
    // How it found its work: the reads of the case collection (or, with none seen, every call tied
    // to no case). Other untied calls are listed apart: they may be another component's, run by the
    // same client.
    std::set<std::string> poll_labels;
    for (const auto& e : poll_calls) poll_labels.insert(e.label);
    ojson polls = ojson::object(), untied = ojson::object();
    // Only the reads that found the work are "how it found work". Every other call the component made
    // that no case explains is part of the work the plan doesn't hold (a call per line item, a lookup
    // feeding a value, a write on another system), or unrelated. A person says which, before anything
    // is generated: never dropped in silence.
    for (const auto& [l, n] : unlinked) {
      if (n <= 0) continue;
      (poll_labels.count(l) ? polls : untied)[l] = n;
    }
    if (!polls.empty()) trigger["old_found_work_by"] = polls;
    if (!untied.empty()) {
      trigger["calls_tied_to_no_case"] = untied;
      for (const auto& [l, n] : untied.items())
        questions.push_back({{"about", "untied: " + l},
                             {"question", n.dump() + " calls of " + l + " by this component aren't tied to any " + singular +
                                              ": part of the work this plan doesn't hold yet (a call per item, a lookup that feeds a "
                                              "value, a write on another system), or unrelated? The plan can't generate them until "
                                              "a person says"}});
    }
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
  if (!poll_calls.empty()) {
    // How the old component found its work: reading the case collection, how often, how far apart.
    std::vector<double> gaps;
    for (std::size_t i = 1; i < poll_calls.size(); ++i) gaps.push_back(poll_calls[i].t - poll_calls[i - 1].t);
    std::sort(gaps.begin(), gaps.end());
    ojson poll = {{"system", poll_calls.front().tool}, {"operation", poll_calls.front().op}, {"path", poll_calls.front().raw_path},
                  {"reads", static_cast<long long>(poll_calls.size())}};
    if (poll_calls.front().raw_query.is_object()) poll["query_first"] = ojson::parse(poll_calls.front().raw_query.dump());
    if (!gaps.empty()) poll["median_gap_seconds"] = std::round(gaps[gaps.size() / 2]);
    trigger["observed_poll"] = poll;
  }
  if (events.empty() && after.empty()) {
    // Nothing shows what the work follows: a person says how the replacement starts.
    std::string how = poll_calls.empty() ? "no event for a " + singular + " was recorded"
                                         : "it read " + poll_calls.front().op + " " + std::to_string(poll_calls.size()) +
                                               (poll_calls.size() == 1 ? " time" : " times") + " and handled the " + case_resource +
                                               " it found new";
    questions.push_back({{"about", "trigger"},
                         {"question", "how should the replacement start? The old one: " + old_trigger + "; " + how +
                                          ". Poll the same collection (how often, and from which " + singular +
                                          " on), or start on an event the recordings don't show?"}});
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
    // Otherwise a value of the case the write sends and an earlier read on the same system looked
    // for (a contact created with the email a search looked up), or the case's own id in the body.
    for (const auto& f : st["fields"]) {
      if (!key.empty()) break;
      const auto& src = f["source"];
      if ((src["kind"] != "copy" && src["kind"] != "template") || !src["from"].get<std::string>().starts_with(singular + ".")) continue;
      for (const auto& r : steps) {
        if (r["n"] >= st["n"] || r["access"] != "read" || r["system"] != st["system"]) continue;
        for (const auto& rf : r["fields"]) {
          if (rf["source"] == src) {
            key = f["path"].get<std::string>();
            checked_by = "step " + std::to_string(r["n"].get<long long>());
          }
        }
      }
    }
    for (const auto& f : st["fields"]) {
      if (key.empty() && f["source"]["kind"] == "copy" && f["source"]["from"] == singular + "." + id_field &&
          f["path"].get<std::string>().starts_with("body.")) {
        key = f["path"].get<std::string>();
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
  {
    ojson choice = {{"by", case_by}, {"why", case_why}};
    if (!many_t.empty()) choice["collection"] = many_t;
    choice["id_field"] = id_field;
    choice["candidates"] = case_candidates;
    plan["case_choice"] = choice;
  }
  plan["cases"] = per_case.size();
  plan["cases_on_main_path"] = main_cases.size();
  plan["calls_tied_to_cases_by"] = basis;
  plan["trigger"] = trigger;
  plan["preconditions"] = preconditions;
  plan["lifecycle"] = lifecycle;
  plan["steps"] = steps;
  plan["standards"] = standards;
  if (!sharing.empty()) plan["shares_its_client_with"] = sharing;
  if (by_process) plan["calls_attributed_by"] = "the script that made each call, as the kernel observer recorded it";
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
      if (!e.raw_query.is_null()) j["query"] = ojson::parse(e.raw_query.dump());
      return j;
    };
    ojson cases = ojson::array();
    for (const auto& c : main_cases) {
      const double start = per_case[c][0]->t;
      ojson cj = ojson::object();
      cj["id"] = c;
      cj["start"] = start;
      // As known strictly before the old component's first step, and what its own first reads of the
      // case by id answered (reading the order it was about to work on is how it learned that state).
      double known = start;
      for (const Rec* e : per_case[c]) {
        if (case_call(*e) != 1 || e->method != "GET" || e->raw_path.substr(e->raw_path.rfind('/') + 1) != c) break;
        known = e->t + 1e-6;
      }
      cj["state"] = ojson::parse(snapshot_at(c, known).dump());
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
  if (p.contains("case_choice")) {
    s << "**Case kind.** " << p["case"].get<std::string>() << ": " << p["case_choice"]["why"].get<std::string>() << ".\n\n";
  }
  const auto& t = p["trigger"];
  s << "**Trigger.** Old: " << t["old"].get<std::string>() << ".";
  if (t.contains("work_follows")) s << " The work follows \"" << t["work_follows"].get<std::string>() << "\".";
  if (t.contains("observed_poll")) {
    const auto& o = t["observed_poll"];
    s << " It found its work by reading `" << o["operation"].get<std::string>() << "` (" << o["system"].get<std::string>() << ", "
      << o["reads"].dump() << (o["reads"] == 1 ? " time" : " times") << (o.contains("median_gap_seconds") ? ", about " + o["median_gap_seconds"].dump() + " s apart" : "")
      << ").";
  }
  for (const auto& pc : p["preconditions"]) {
    s << " It starts only when `" << pc["field"].get<std::string>() << "` is `" << pc["value"].get<std::string>() << "` ("
      << pc["support"].get<std::string>() << ").";
  }
  s << "\n\n## Steps\n";
  for (const auto& st : p["steps"]) {
    s << "\n### " << st["n"].dump() << ". " << st["label"].get<std::string>() << " (" << st["system"].get<std::string>() << ", "
      << st["access"].get<std::string>() << ")\n\n";
    if (st.contains("only_if")) {
      s << "Only if step " << st["only_if"]["step"].dump() << " found nothing (" << st["only_if"]["support"].get<std::string>() << ").\n\n";
    }
    s << "| Field | Comes from | Seen in |\n|---|---|---|\n";
    for (const auto& f : st["fields"]) {
      const auto& src = f["source"];
      std::string from = src["kind"].get<std::string>();
      if (src.contains("text")) from = "pattern `" + src["text"].get<std::string>() + "`";
      else if (src.contains("from")) from += " of `" + src["from"].get<std::string>() + "`";
      if (src.contains("normalised")) from += " (" + src["normalised"].get<std::string>() + ")";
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
