#include "optum/model.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <unordered_map>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>

#include "optum/answers.hpp"
#include "optum/infer.hpp"
#include "optum/usage.hpp"
#include "optum/simplicity.hpp"

namespace optum {

// Content hash for staleness (FNV-1a, 64 bits): detects change, not tampering.
std::string content_hash(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return "missing";
  std::uint64_t h = 1469598103934665603ULL;
  char buf[65536];
  while (in.read(buf, sizeof buf) || in.gcount() > 0) {
    for (std::streamsize i = 0; i < in.gcount(); ++i) {
      h ^= static_cast<unsigned char>(buf[i]);
      h *= 1099511628211ULL;
    }
  }
  std::ostringstream s;
  s << std::hex << std::setw(16) << std::setfill('0') << h;
  return s.str();
}

namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;
namespace fs = std::filesystem;

// --------------------------------------------------------------------------------- provenance

ojson inputs_json(const std::set<std::string>& paths) {
  ojson out = ojson::array();
  for (const auto& p : paths) out.push_back({{"path", p}, {"hash", content_hash(p)}});
  return out;
}

// --------------------------------------------------------------------------------- deployment

struct Deployment {
  std::map<std::string, std::vector<std::string>> hosts;     // system -> host[:port]
  std::map<std::string, std::set<std::string>> regulated;    // system -> resources
  std::map<std::string, std::vector<std::string>> runs;      // client -> unit patterns
  std::map<std::string, std::string> actors;                 // client -> who (outside the company's code)
  std::vector<std::pair<std::string, std::string>> built;     // unit pattern -> which stage built it (the loop back)
};

std::vector<std::string> strings(const json& v, const std::string& where) {
  if (!v.is_array()) throw IrError("deployment: " + where + " must be a list of strings");
  std::vector<std::string> out;
  for (const auto& x : v) {
    if (!x.is_string()) throw IrError("deployment: " + where + " must be a list of strings");
    out.push_back(x.get<std::string>());
  }
  return out;
}

Deployment load_deployment(const fs::path& p) {
  std::ifstream in(p);
  if (!in) throw IrError(p.string() + ": cannot open");
  json j;
  try {
    j = json::parse(in);
  } catch (const json::exception& e) {
    throw IrError(p.string() + ": invalid JSON: " + e.what());
  }
  Deployment d;
  if (j.contains("systems")) {
    for (const auto& [name, s] : j["systems"].items()) {
      d.hosts[name] = strings(s.value("hosts", json::array()), "systems." + name + ".hosts");
      for (const auto& r : strings(s.value("regulated", json::array()), "systems." + name + ".regulated")) {
        d.regulated[name].insert(r);
      }
    }
  }
  if (j.contains("runs")) {
    for (const auto& [client, units] : j["runs"].items()) d.runs[client] = strings(units, "runs." + client);
  }
  if (j.contains("actors")) {
    for (const auto& [client, who] : j["actors"].items()) d.actors[client] = who.is_string() ? who.get<std::string>() : "";
  }
  if (j.contains("built")) {
    if (!j["built"].is_object()) throw IrError("deployment: built must be an object (unit pattern -> what built it)");
    for (const auto& [unit, what] : j["built"].items()) d.built.emplace_back(unit, what.is_string() ? what.get<std::string>() : "");
  }
  return d;
}

bool matches(const std::string& pattern, const std::string& unit) {
  if (!pattern.empty() && pattern.back() == '*') return unit.starts_with(pattern.substr(0, pattern.size() - 1));
  return pattern == unit;
}

// ------------------------------------------------------------------------- reads on a schedule
//
// A client that reads the same thing again and again at a steady interval: a poll, or a sweep
// that pages through a whole list each time. Calls less than a minute apart are one sweep; three or
// more sweeps whose starts are mostly (3 in 4) within a quarter of the median interval are a
// schedule. Set against how many writes reached that system in the window (the changes there were
// to notice), it shows reading that far outruns the work. HTTP GETs only.
double epoch_seconds(const std::string& t);  // below, with the workflows

ojson find_scheduled_reads(const std::map<std::string, std::vector<json>>& by_tool, const Deployment& dep,
                           const std::vector<std::string>& unit_ids, const std::map<std::string, std::string>& actor_of) {
  constexpr double kSweepGap = 60.0, kSpread = 0.25, kRegular = 0.75;
  struct Read {
    double at;
    std::string query;
  };
  ojson out = ojson::array();
  for (const auto& [tool, recs] : by_tool) {
    std::map<std::pair<std::string, std::string>, std::vector<Read>> reads;  // (client, path) -> reads
    long long writes = 0;
    for (const auto& r : recs) {
      const std::string method = r.value("method", "");
      const std::string client = r.contains("client") && r["client"].is_string() ? r["client"].get<std::string>() : "unknown";
      if (method != "GET") {
        if (!method.empty() && method != "HEAD" && method != "OPTIONS") ++writes;
        continue;
      }
      std::string path = r.value("path", "");
      path = path.substr(0, path.find('?'));
      const json& q = r.contains("query") ? r["query"] : json();
      reads[{client, path}].push_back({epoch_seconds(r.value("started", "")), q.is_object() ? q.dump() : ""});
    }
    for (auto& [key, rs] : reads) {
      const auto& [client, path] = key;
      std::sort(rs.begin(), rs.end(), [](const Read& a, const Read& b) { return a.at < b.at; });
      std::vector<std::size_t> sizes;
      std::vector<double> starts;
      for (std::size_t i = 0; i < rs.size(); ++i) {
        if (i == 0 || rs[i].at - rs[i - 1].at > kSweepGap) {
          starts.push_back(rs[i].at);
          sizes.push_back(0);
        }
        ++sizes.back();
      }
      if (starts.size() < 3) continue;
      std::vector<double> gaps;
      for (std::size_t i = 1; i < starts.size(); ++i) gaps.push_back(starts[i] - starts[i - 1]);
      std::vector<double> sorted_gaps = gaps;
      std::sort(sorted_gaps.begin(), sorted_gaps.end());
      const double every = sorted_gaps[sorted_gaps.size() / 2];
      std::size_t steady = 0;
      for (double g : gaps)
        if (std::abs(g - every) <= kSpread * every) ++steady;
      const double share = static_cast<double>(steady) / static_cast<double>(gaps.size());
      if (share < kRegular) continue;
      std::sort(sizes.begin(), sizes.end());
      std::set<std::string> queries;
      for (const auto& r : rs) queries.insert(r.query);
      // Who: the component the client runs, if one; else what the traffic was attributed to.
      std::string who = client;
      if (const auto rit = dep.runs.find(client); rit != dep.runs.end()) {
        std::vector<std::string> units;
        for (const auto& u : unit_ids)
          for (const auto& p : rit->second)
            if (matches(p, u)) {
              units.push_back(u);
              break;
            }
        if (units.size() == 1) who = units.front();
        else
          for (const auto& [k, a] : actor_of)
            if (k.starts_with(client + "|" + tool + "|GET ")) {
              who = a;
              break;
            }
      }
      out.push_back({{"client", client},
                     {"component", who},
                     {"system", tool},
                     {"reads", "GET " + path},
                     {"sweeps", static_cast<long long>(starts.size())},
                     {"calls", static_cast<long long>(rs.size())},
                     {"calls_per_sweep", static_cast<long long>(sizes[sizes.size() / 2])},
                     {"every_seconds", std::round(every)},
                     {"steady", std::round(share * 100.0) / 100.0},
                     {"pages", queries.size() > 1 && sizes[sizes.size() / 2] > 1},
                     {"writes_to_system", writes},
                     {"rule", "GETs less than a minute apart are one sweep; three or more sweeps, 3 in 4 starting within a quarter "
                              "of the median interval; writes_to_system counts every write any client made to the system in the "
                              "window (the changes there were to notice)"}});
    }
  }
  return out;
}

// --------------------------------------------------------------------------------- operations

struct OpUse {
  std::string system, op, endpoint, access, resource;
  std::vector<std::string> status_sent;
  long long calls = 0;
  std::set<std::string> evidence;  // static, recorded
  std::set<std::string> functions, clients, request_fields;
  bool static_exact = true;
  bool shared_client = false;  // its traffic came from a client that runs several components
  bool not_in_code = false;    // attributed by the deployment alone: its client runs only this component

  std::string key() const {
    std::string k = system + " | " + op;
    for (const auto& s : status_sent) k += " | status " + s;
    return k;
  }
};

std::string access_of(const std::string& op, const std::string& method) {
  if (op.starts_with("rpc ")) {
    static const std::set<std::string> reads = {"search", "search_read", "search_count", "read", "fields_get",
                                                "name_search", "read_group", "check_access_rights"};
    if (op.starts_with("rpc common.") || op.starts_with("rpc db.")) return "read";
    const auto dot = op.rfind('.');
    return reads.count(op.substr(dot + 1)) ? "read" : "write";
  }
  if (method.empty()) return "unknown";
  return method == "GET" || method == "HEAD" || method == "OPTIONS" ? "read" : "write";
}

struct Component {
  std::string id, frontend, trigger;
  std::map<std::string, OpUse> ops;                 // by key
  std::set<std::string> static_endpoints;           // "system|METHOD|path"
  std::set<std::string> observed_endpoints;
  std::set<std::string> observed_paths;             // "system|path": for static uses whose method isn't known
  std::set<std::string> files, dependents, recordings;
  long long calls = 0, steps = 0;  // steps: an automation flow's nodes
  bool never_ran = false;
  bool uses_declared = false;  // traffic reached it through the deployment's runs (declared)
};

std::string ep_key(const std::string& system, const std::string& method, const std::string& path) {
  return system + "|" + method + "|" + path;
}

// The unit a node belongs to: the longest unit id that prefixes it at a separator.
std::string unit_of(const std::string& node, const std::vector<std::string>& units) {
  std::string best;
  for (const auto& u : units) {
    if (u.size() > best.size() && node.starts_with(u) &&
        (node.size() == u.size() || std::string("./#:").find(node[u.size()]) != std::string::npos)) {
      best = u;
    }
  }
  return best;
}

std::string join(const std::vector<std::string>& v, const std::string& sep) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i) out += (i ? sep : "") + v[i];
  return out;
}

std::vector<std::string> sorted(const std::set<std::string>& s) { return {s.begin(), s.end()}; }

// Weakest evidence wins: a conclusion is never more certain than what it needs.
std::string weakest(const std::set<std::string>& kinds) {
  for (const char* k : {"inferred", "declared", "recorded", "exact"}) {
    if (kinds.count(k)) return k;
  }
  return "exact";
}


// ---------------------------------------------------------------------------------- workflows
//
// Process mining over the recordings: every write is tied to the business record it belongs to
// (a case: an order), steps are who did what, and a workflow is the sequences of steps cases go
// through, with how many cases and how long each transition takes. Links are evidence too:
// a record's own id, a field named after the case's resource (order_id), or text mentioning it
// ("order 41", weaker). Ambiguous matches are skipped, never guessed.

// Seconds since the epoch from an ISO-8601 UTC time ("2026-11-20T10:00:01.123Z" or "+00:00").
double epoch_seconds(const std::string& t) {
  int y = 0, mo = 0, d = 0, h = 0, mi = 0;
  double sec = 0;
  if (std::sscanf(t.c_str(), "%d-%d-%dT%d:%d:%lf", &y, &mo, &d, &h, &mi, &sec) != 6) return -1;
  y -= mo <= 2;  // days from civil (H. Hinnant)
  const int era = (y >= 0 ? y : y - 399) / 400;
  const int yoe = y - era * 400;
  const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const long long days = static_cast<long long>(era) * 146097 + doe - 719468;
  return static_cast<double>(days) * 86400.0 + h * 3600.0 + mi * 60.0 + sec;
}

// A value read from an id field (id, order_id, an RPC's result) as an id: a number, or a short token
// with a digit and no spaces (SO00012, INV-2026-0001, a UUID: the audit's W13).
std::string id_text(const json& v) {
  if (v.is_number_integer()) return std::to_string(v.get<long long>());
  if (v.is_string()) {
    const auto& str = v.get_ref<const std::string&>();
    const bool token = !str.empty() && str.size() <= 64 &&
                       std::all_of(str.begin(), str.end(), [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '-' || ch == '_' || ch == '.'; });
    if (token && std::any_of(str.begin(), str.end(), [](char ch) { return ch >= '0' && ch <= '9'; })) return str;
  }
  return "";
}

// The last name in a field path: metadata[order_id] -> order_id, data.object.metadata.order_id -> order_id.
std::string last_name(const std::string& key) {
  std::string k = key;
  while (!k.empty() && k.back() == ']') k.pop_back();
  const auto cut = k.find_last_of(".[");
  return cut == std::string::npos ? k : k.substr(cut + 1);
}

void flatten(const json& v, const std::string& prefix, std::vector<std::pair<std::string, json>>& out, int depth = 0) {
  if (depth > 6) return;
  if (v.is_object()) {
    for (const auto& [k, x] : v.items()) flatten(x, prefix.empty() ? k : prefix + "." + k, out, depth + 1);
  } else if (v.is_array()) {
    for (const auto& x : v) flatten(x, prefix, out, depth + 1);
  } else {
    out.emplace_back(prefix, v);  // a copy: the record it came from may be a temporary
  }
}


// ------------------------------------------------------------------------------ amounts
//
// Amount agreement is evidence for billing, so it is reported only when the structure is
// unambiguous; anything else is "not observable".

// A number, or a string that is entirely a decimal number.
bool as_amount(const json& v, double& out) {
  if (v.is_number()) {
    out = v.get<double>();
    return true;
  }
  if (!v.is_string()) return false;
  const auto& str = v.get_ref<const std::string&>();
  const std::size_t start = !str.empty() && str[0] == '-' ? 1 : 0;
  std::size_t digits = 0, dots = 0;
  for (std::size_t k = start; k < str.size(); ++k) {
    if (std::isdigit(static_cast<unsigned char>(str[k]))) ++digits;
    else if (str[k] == '.' && ++dots == 1 && digits > 0) continue;
    else return false;
  }
  if (!digits || str.back() == '.') return false;
  out = std::stod(str);
  return true;
}

bool id_like(const std::string& name) { return name == "id" || name == "ids" || name.ends_with("_id"); }

// A line item: an object (alone or the last object of an ORM command like [0, 0, {...}]) with
// exactly two numeric fields, ids aside. Gives the pair's names and product.
bool line_item(const json& v, std::pair<std::string, std::string>& names, double& product) {
  const json* o = &v;
  if (v.is_array()) {
    o = nullptr;
    for (const auto& x : v) {
      if (x.is_object()) o = &x;
    }
  }
  if (!o || !o->is_object()) return false;
  std::vector<std::pair<std::string, double>> nums;
  for (const auto& [k, x] : o->items()) {
    double d;
    if (!id_like(k) && x.is_number() && as_amount(x, d)) nums.emplace_back(k, d);
  }
  if (nums.size() != 2) return false;
  std::sort(nums.begin(), nums.end());
  names = {nums[0].first, nums[1].first};
  product = nums[0].second * nums[1].second;
  return true;
}

// Lists of line items in a record's fields: every element must be one, with the same two fields.
void find_lines(const json& v, std::vector<double>& sums, int depth = 0) {
  if (depth > 6) return;
  if (v.is_object()) {
    for (const auto& [k, x] : v.items()) {
      if (x.is_array() && !x.empty()) {
        std::pair<std::string, std::string> first, n;
        double prod, total = 0;
        bool all = true;
        std::size_t items = 0;
        for (const auto& it : x) {
          if (!line_item(it, n, prod)) {
            all = false;
            break;
          }
          if (!items++) first = n;
          else if (n != first) all = false;
          total += prod;
        }
        if (all) {
          sums.push_back(total);
          continue;
        }
      }
      find_lines(x, sums, depth + 1);
    }
  } else if (v.is_array()) {
    for (const auto& x : v) find_lines(x, sums, depth + 1);
  }
}

// The amount of a created record: the sum of quantity x unit price over its one list of lines.
bool record_amount(const json& fields, double& amount) {
  std::vector<double> sums;
  find_lines(fields, sums);
  if (sums.size() != 1) return false;
  amount = sums[0];
  return true;
}

// The case's total: the numeric field of the case records that its own writes and reads carry,
// constant across them, and not smaller than any other such field. Unique, or nothing.
std::map<std::string, double> case_totals(const std::map<std::string, std::vector<json>>& by_tool, const std::string& system,
                                          const std::string& resource, const std::set<std::string>& ids, std::string& field) {
  std::map<std::string, std::map<std::string, std::vector<double>>> seen;  // field -> case -> values
  auto observe = [&](const json& rec, const std::string& id) {
    if (!rec.is_object() || !ids.count(id)) return;
    for (const auto& [k, x] : rec.items()) {
      double d;
      if (id_like(k) || !as_amount(x, d)) continue;
      if (x.is_string() && x.get_ref<const std::string&>() == id) continue;  // the order number
      seen[k][id].push_back(d);
    }
  };
  const auto tit = by_tool.find(system);
  if (tit == by_tool.end()) return {};
  for (const auto& r : tit->second) {
    const std::string raw = r.value("path", "");
    const std::string path = template_path(raw);
    const bool has_id = path.ends_with("/{}");
    const std::string res_path = has_id ? path.substr(0, path.size() - 3) : path;
    const auto cut = res_path.find_last_of('/');
    if ((cut == std::string::npos ? res_path : res_path.substr(cut + 1)) != resource) continue;
    const json body = r.contains("request") && r["request"].is_object() && r["request"].contains("body") ? r["request"]["body"] : json();
    const json resp = r.contains("response") && r["response"].is_object() && r["response"].contains("body") ? r["response"]["body"] : json();
    std::string own = has_id ? raw.substr(raw.find_last_of('/') + 1) : "";
    if (own.empty() && resp.is_object() && resp.contains("id")) own = id_text(resp["id"]);
    observe(body, own);
    if (resp.is_object() && resp.contains("id")) observe(resp, id_text(resp["id"]));
    else if (resp.is_array()) {
      for (const auto& x : resp) {
        if (x.is_object() && x.contains("id")) observe(x, id_text(x["id"]));
      }
    }
  }
  std::map<std::string, std::map<std::string, double>> usable;  // field -> case -> its constant value
  for (const auto& [f, cases] : seen) {
    for (const auto& [c, vals] : cases) {
      bool same = true;
      for (const double d : vals) same = same && std::fabs(d - vals[0]) <= 0.005;
      if (same) usable[f][c] = vals[0];
    }
  }
  std::vector<std::string> best;
  for (const auto& [f, cases] : usable) {
    bool dominates = true;
    for (const auto& [c, v] : cases) {
      for (const auto& [g, gc] : usable) {
        const auto it = gc.find(c);
        if (g != f && it != gc.end() && it->second > v + 0.005) dominates = false;
      }
    }
    if (dominates) best.push_back(f);
  }
  if (best.size() != 1) return {};
  field = best[0];
  return usable[best[0]];
}

struct Event {
  double at;
  std::string client, actor, action;
  std::string step, record, refs_field, refs_text;  // record: "system|resource|id"
  std::string resource_key;                          // "system|resource" of its own record
  bool lifecycle = false;                            // it sets a status on its record
  json created;                                      // for a create: the fields of the new record
};

// A read (REST GET, an RPC read) with the distinctive values its answer held: value -> field.
struct Read {
  double at;
  std::string client, actor, system, resource, own;
  std::unordered_map<std::string, std::string> values;
  std::set<std::string> ids;  // the records a list answer held (their "id"s)
};

// A value distinctive enough to follow from a read into a write: a number other than a tiny one, a
// string of 3 to 200 characters. Numbers and numeric strings meet in one form ("15.00" is 15).
std::string flow_key(const json& v) {
  double d = 0;
  if (v.is_number()) d = v.get<double>();
  else if (v.is_string()) {
    const auto& s = v.get_ref<const std::string&>();
    char* end = nullptr;
    d = std::strtod(s.c_str(), &end);
    if (s.empty() || end != s.c_str() + s.size()) return s.size() >= 3 && s.size() <= 200 ? "s:" + s : "";
  } else {
    return "";
  }
  if (std::fabs(d) < 3 || std::isnan(d)) return "";
  char buf[48];
  std::snprintf(buf, sizeof buf, "n:%.2f", d);
  return buf;
}

// Every kind of case's workflow, the most records first (an empty array when no record has a lifecycle).
ojson derive_workflows(const std::map<std::string, std::vector<json>>& by_tool,
                       const std::map<std::string, std::string>& actor_of) {
  std::vector<Event> events;
  std::vector<Read> reads;
  std::vector<std::vector<std::pair<std::string, json>>> values;  // per event: its fields, flattened
  // A read's actor and what it read: its answer's distinctive values (at most 2000), for value flow.
  auto add_read = [&](const json& r, const std::string& tool, const std::string& method, const std::string& path,
                      const std::string& resource, const std::string& own, const json& answer) {
    const json& cl = r.contains("client") ? r["client"] : json();
    const std::string client = cl.is_string() ? cl.get<std::string>() : "unknown";
    const auto ait = actor_of.find(client + "|" + tool + "|" + method + " " + path);
    Read rd{epoch_seconds(r.value("started", "")), client, ait == actor_of.end() ? client : ait->second, tool, resource, own, {}, {}};
    if (answer.is_array())
      for (const auto& x : answer)
        if (x.is_object() && x.contains("id")) {
          const std::string id = id_text(x["id"]);
          if (!id.empty()) rd.ids.insert(id);
        }
    std::vector<std::pair<std::string, json>> flat;
    flatten(answer, "", flat);
    for (std::size_t k = 0; k < flat.size() && rd.values.size() < 2000; ++k) {
      const std::string key = flow_key(flat[k].second);
      if (!key.empty()) rd.values.emplace(key, flat[k].first.empty() ? "(the answer)" : flat[k].first);
    }
    reads.push_back(std::move(rd));
  };
  std::map<std::string, std::set<std::string>> records;           // "system|resource" -> ids
  std::map<std::string, std::set<std::string>> lifecycle_records;  // the same, for records whose status is set
  for (const auto& [tool, recs] : by_tool) {
    for (const auto& r : recs) {
      const std::string method = r.value("method", "");
      const std::string raw_path = r.value("path", "");
      const std::string path = template_path(raw_path);
      const json body = r.contains("request") && r["request"].is_object() && r["request"].contains("body") ? r["request"]["body"] : json();
      const json resp = r.contains("response") && r["response"].is_object() && r["response"].contains("body") ? r["response"]["body"] : json();
      std::string action, resource, own;
      const json* fields = &body;
      const json params = body.is_object() && body.contains("params") ? body["params"] : json();
      const bool rpc = params.is_object() && params.value("service", "") == "object" && params.contains("args") &&
                       params["args"].is_array() && params["args"].size() >= 5;
      if (rpc) {
        const json& args = params["args"];
        resource = args[3].is_string() ? args[3].get<std::string>() : "";
        const std::string m = args[4].is_string() ? args[4].get<std::string>() : "";
        if (access_of("rpc " + resource + "." + m, "POST") != "write") {
          const json first = args.size() > 5 && args[5].is_array() && !args[5].empty() ? args[5][0] : json();
          add_read(r, tool, method, path, resource, id_text(first.is_array() && !first.empty() ? first[0] : first),
                   resp.is_object() && resp.contains("result") ? resp["result"] : json());
          continue;
        }
        const json rest = args.size() > 5 ? args[5] : json::array();
        if (m == "create") {
          action = "create " + resource;
          own = id_text(resp.is_object() && resp.contains("result") ? resp["result"] : json());
          if (rest.is_array() && !rest.empty()) fields = &args[5][0];
        } else {
          action = (m == "write" ? "update " : m + " ") + resource;
          const json first = rest.is_array() && !rest.empty() ? rest[0] : json();
          own = id_text(first.is_array() && !first.empty() ? first[0] : first);
          // A write that moves a lifecycle field (Odoo's state): a lifecycle step, like a status set over REST.
          if (m == "write" && rest.is_array() && rest.size() >= 2) {
            const auto lf = lifecycle_fields(rest[1]);
            if (!lf.empty()) action = lf[0].first == "status" ? "set status " + lf[0].second : "set " + lf[0].first + " " + lf[0].second;
          }
        }
      } else {
        if (method == "GET") {
          const bool has_id = path.ends_with("/{}");
          const std::string rp = has_id ? path.substr(0, path.size() - 3) : path;
          const auto rc = rp.find_last_of('/');
          add_read(r, tool, method, path, rc == std::string::npos ? rp : rp.substr(rc + 1),
                   has_id ? raw_path.substr(raw_path.find_last_of('/') + 1) : "", resp);
          continue;
        }
        if (method == "HEAD" || method == "OPTIONS" || method.empty()) continue;
        std::string last_raw;
        {
          const auto cut = raw_path.find_last_of('/');
          last_raw = cut == std::string::npos ? raw_path : raw_path.substr(cut + 1);
        }
        const bool path_has_id = path.ends_with("/{}");
        std::string res_path = path_has_id ? path.substr(0, path.size() - 3) : path;
        const auto cut = res_path.find_last_of('/');
        resource = cut == std::string::npos ? res_path : res_path.substr(cut + 1);
        const auto lf = lifecycle_fields(body);  // status, state, stage, fields.Status...
        if (path_has_id) own = last_raw;
        else if (resp.is_object() && resp.contains("id")) own = id_text(resp["id"]);
        else if (resp.is_object() && resp.contains("data") && resp["data"].is_object() && resp["data"].contains("id")) own = id_text(resp["data"]["id"]);  // JSON:API
        if (!lf.empty()) action = lf[0].first == "status" ? "set status " + lf[0].second : "set " + lf[0].first + " " + lf[0].second;
        else if (method == "POST") action = own.empty() ? "send to " + resource : "create " + resource;
        else if (method == "DELETE") action = "delete " + resource;
        else action = "update " + resource;
      }
      const json& cl = r.contains("client") ? r["client"] : json();
      const std::string client = cl.is_string() ? cl.get<std::string>() : "unknown";
      const auto ait = actor_of.find(client + "|" + tool + "|" + method + " " + path);
      Event e;
      e.at = epoch_seconds(r.value("started", ""));
      e.client = client;
      e.actor = ait == actor_of.end() ? client : ait->second;
      e.action = action;
      e.step = e.actor + ": " + action;
      e.resource_key = tool + "|" + resource;
      e.record = own.empty() ? "" : e.resource_key + "|" + own;
      e.lifecycle = action.starts_with("set ");  // set status, set state, set stage...
      if (action.starts_with("create ")) e.created = *fields;
      if (!own.empty()) {
        records[e.resource_key].insert(own);
        if (e.lifecycle) lifecycle_records[e.resource_key].insert(own);
      }
      events.push_back(e);
      std::vector<std::pair<std::string, json>> flat;
      flatten(*fields, "", flat);
      values.push_back(std::move(flat));
    }
  }
  // The kinds of case: every resource with a lifecycle (its status set by writes), the most records
  // first (orders, then tickets, say). Each gets its own workflow: its cases, their steps, what was
  // made for them. A kind whose records were mostly made for another kind's cases (an invoice per
  // order) is marked part of it.
  // As many records: the kind seen first (an order comes before the invoice made for it).
  std::map<std::string, double> first_seen;
  for (const auto& e : events)
    if (!first_seen.count(e.resource_key) || e.at < first_seen[e.resource_key]) first_seen[e.resource_key] = e.at;
  std::vector<std::string> kinds;
  for (const auto& [k, ids] : lifecycle_records) kinds.push_back(k);
  std::stable_sort(kinds.begin(), kinds.end(), [&](const std::string& a, const std::string& b) {
    const auto na = lifecycle_records[a].size(), nb = lifecycle_records[b].size();
    return na != nb ? na > nb : first_seen[a] < first_seen[b];
  });
  // One kind's workflow, and the records it tied to its cases ("system|resource|id" -> case).
  auto workflow_of = [&](const std::string& case_key, std::map<std::string, std::string>& linked) -> ojson {
    ojson out = ojson::object();
    const std::string case_system = case_key.substr(0, case_key.find('|'));
    const std::string case_resource = case_key.substr(case_key.find('|') + 1);
    std::string singular = case_resource;
    if (singular.size() > 1 && singular.back() == 's') singular.pop_back();
    const std::set<std::string>& case_ids = records[case_key];

    std::vector<std::size_t> order(events.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return events[a].at < events[b].at; });
    std::map<std::string, std::vector<std::pair<double, std::string>>> steps;  // case id -> (time, step)
    std::map<std::size_t, std::string> case_of;  // event -> its case
    std::map<std::string, long long> basis;
    std::map<std::string, std::map<std::string, std::set<std::string>>> by_actor;  // actor -> action -> cases
    long long unlinked = 0;
    struct Created {
      std::string c, actor, system, resource, record;
      json fields;
    };
    std::vector<Created> created;  // records created in other systems, with the case each belongs to
    for (const std::size_t i : order) {
      const Event& e = events[i];
      std::string c, why;
      if (!e.record.empty() && e.resource_key == case_key) {
        c = e.record.substr(e.record.rfind('|') + 1);
        why = "own id";
      } else if (!e.record.empty() && linked.count(e.record)) {
        c = linked[e.record];
        why = "linked record";
      } else {
        std::set<std::string> by_field, by_text;
        for (const auto& [key, v] : values[i]) {
          const std::string name = last_name(key);
          if (name == singular + "_id" || name == singular) {
            const std::string id = id_text(v);
            if (case_ids.count(id)) by_field.insert(id);
          } else if (v.is_string()) {
            const auto& str = v.get_ref<const std::string&>();
            // A business-style id in text (SO00012, INV-2026-0001: letters and digits, five or more
            // characters) that is exactly one of the cases' ids names it by itself: that distinctive,
            // it can't be a count or a date.
            for (std::size_t k = 0; k < str.size();) {
              std::size_t j = k;
              while (j < str.size() && (std::isalnum(static_cast<unsigned char>(str[j])) || str[j] == '-' || str[j] == '_')) ++j;
              if (j > k) {
                std::string tok = str.substr(k, j - k);
                while (!tok.empty() && (tok.back() == '-' || tok.back() == '_')) tok.pop_back();
                const bool letter = std::any_of(tok.begin(), tok.end(), [](char ch) { return std::isalpha(static_cast<unsigned char>(ch)); });
                const bool digit = std::any_of(tok.begin(), tok.end(), [](char ch) { return std::isdigit(static_cast<unsigned char>(ch)); });
                if (tok.size() >= 5 && letter && digit && case_ids.count(tok)) by_text.insert(tok);
              }
              k = j + 1;
            }
            // A number in text names the case only when the case's own word comes right before it
            // ("order 41", "Order #41", "order: 41"): "batch 7" or "ref 2026-11" never does.
            if (std::none_of(str.begin(), str.end(), [](char ch) { return std::isalpha(static_cast<unsigned char>(ch)); })) continue;
            std::string tok;
            std::size_t tok_start = 0;
            for (std::size_t k = 0; k <= str.size(); ++k) {
              if (k < str.size() && std::isdigit(static_cast<unsigned char>(str[k]))) {
                if (tok.empty()) tok_start = k;
                tok += str[k];
                continue;
              }
              if (!tok.empty() && case_ids.count(tok) && (k == str.size() || !std::isalnum(static_cast<unsigned char>(str[k])))) {
                std::size_t b = tok_start;
                while (b > 0 && (str[b - 1] == ' ' || str[b - 1] == '#' || str[b - 1] == ':' || str[b - 1] == '-' || str[b - 1] == '.')) --b;
                std::size_t w = b;
                while (w > 0 && std::isalpha(static_cast<unsigned char>(str[w - 1]))) --w;
                std::string word = str.substr(w, b - w);
                for (auto& ch : word) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (b < tok_start && (word == singular || word == singular + "s" || word == case_resource)) by_text.insert(tok);
              }
              tok.clear();
            }
          }
        }
        if (by_field.size() == 1) {
          c = *by_field.begin();
          why = "field named " + singular + "_id";
        } else if (by_field.empty() && by_text.size() == 1) {
          c = *by_text.begin();
          why = "text mentioning the " + singular + " (weaker)";
        }
      }
      if (c.empty()) {
        ++unlinked;
        continue;
      }
      if (!e.record.empty() && !linked.count(e.record)) linked[e.record] = c;
      basis[why]++;
      steps[c].emplace_back(e.at, e.step);
      case_of[i] = c;
      by_actor[e.actor][e.action].insert(c);
      const std::string e_system = e.resource_key.substr(0, e.resource_key.find('|'));
      if (e.action.starts_with("create ") && e_system != case_system)
        created.push_back({c, e.actor, e_system, e.action.substr(7), e.record, e.created});
    }

    // Variants (each case's sequence of steps, repeats collapsed) and transitions with timings.
    std::map<std::vector<std::string>, long long> variants;
    std::map<std::pair<std::string, std::string>, std::vector<double>> trans;
    for (auto& [c, seq] : steps) {
      std::vector<std::string> v;
      std::vector<double> at;
      for (const auto& [t, st] : seq) {
        if (!v.empty() && v.back() == st) continue;
        v.push_back(st);
        at.push_back(t);
      }
      variants[v]++;
      for (std::size_t k = 1; k < v.size(); ++k) trans[{v[k - 1], v[k]}].push_back(at[k] - at[k - 1]);
    }
    std::vector<std::pair<std::vector<std::string>, long long>> vs(variants.begin(), variants.end());
    std::stable_sort(vs.begin(), vs.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    ojson variants_json = ojson::array();
    for (std::size_t k = 0; k < vs.size() && k < 10; ++k) variants_json.push_back({{"cases", vs[k].second}, {"steps", vs[k].first}});
    std::vector<std::pair<std::pair<std::string, std::string>, std::vector<double>>> ts(trans.begin(), trans.end());
    std::stable_sort(ts.begin(), ts.end(), [](const auto& a, const auto& b) { return a.second.size() > b.second.size(); });
    ojson trans_json = ojson::array();
    for (auto& [ft, secs] : ts) {
      std::sort(secs.begin(), secs.end());
      const double median = secs.size() % 2 ? secs[secs.size() / 2] : (secs[secs.size() / 2 - 1] + secs[secs.size() / 2]) / 2;
      trans_json.push_back({{"from", ft.first}, {"to", ft.second}, {"cases", static_cast<long long>(secs.size())},
                            {"median_seconds", static_cast<double>(static_cast<long long>(median * 10.0 + 0.5)) / 10.0}});
    }
    ojson basis_json = ojson::object();
    for (const auto& [b, n] : basis) basis_json[b] = n;
    out["case"] = case_system + " " + case_resource;
    out["cases"] = static_cast<long long>(steps.size());
    out["variants"] = variants_json;
    out["more_variants"] = vs.size() > 10 ? static_cast<long long>(vs.size() - 10) : 0;
    out["transitions"] = trans_json;
    out["linked_by"] = basis_json;
    ojson actors = ojson::object();
    for (const auto& [actor, acts] : by_actor) {
      ojson a = ojson::object();
      for (const auto& [act, cs] : acts) a[act] = static_cast<long long>(cs.size());
      actors[actor] = a;
    }
    out["by_actor"] = actors;  // what each actor did, in how many cases
    out["writes_not_linked"] = unlinked;
    // Amounts: each record created for a case, with the case's total and the record's amount where
    // both are observable (the field the total lives in is named, so the claim can be checked).
    std::string total_field;
    const auto totals = case_totals(by_tool, case_system, case_resource, case_ids, total_field);
    auto cents = [](double d) { return std::round(d * 100.0) / 100.0; };
    ojson amounts = ojson::array();
    for (const auto& cr : created) {
      ojson a = ojson::object();
      a["case"] = cr.c;
      a["actor"] = cr.actor;
      a["system"] = cr.system;
      a["resource"] = cr.resource;
      const auto tit = totals.find(cr.c);
      double amount = 0;
      const bool has_amount = record_amount(cr.fields, amount);
      a["case_total"] = tit == totals.end() ? ojson(nullptr) : ojson(cents(tit->second));
      a["record_amount"] = has_amount ? ojson(cents(amount)) : ojson(nullptr);
      a["agree"] = tit == totals.end() || !has_amount ? ojson(nullptr) : ojson(std::fabs(tit->second - amount) <= 0.0100001);
      amounts.push_back(a);
    }
    out["created_records"] = amounts;
    // Reads in the workflow (the audit's #12). A read of a case's record, or of a record linked to
    // one, followed by a write for the same case by the same actor within 10 minutes: read then
    // write. And value flow: a value a write sends that the same actor read in the 10 minutes before,
    // from a record of the same case (its own, or one linked to it), from which resource and field into
    // which. A read of another case's record never counts; a read tied to no case (a lookup) is only a
    // weak correlation, reported apart.
    std::map<std::string, std::vector<const Read*>> reads_of_case;
    for (const auto& rd : reads) {
      const std::string key = rd.system + "|" + rd.resource;
      std::string c;
      if (!rd.own.empty() && key == case_key && case_ids.count(rd.own)) c = rd.own;
      else if (!rd.own.empty() && linked.count(key + "|" + rd.own)) c = linked[key + "|" + rd.own];
      if (!c.empty()) reads_of_case[c].push_back(&rd);
      else if (key == case_key)  // a list of the cases' records: a read of each case it holds
        for (const auto& id : rd.ids)
          if (case_ids.count(id)) reads_of_case[id].push_back(&rd);
    }
    std::map<const Read*, std::set<std::string>> cases_of_read;
    for (const auto& [c, rs] : reads_of_case)
      for (const Read* rd : rs) cases_of_read[rd].insert(c);
    // By the client that made the calls: a read and the write it feeds come from one client, though
    // its actor (the components whose code reaches each endpoint) can differ between them.
    std::map<std::string, std::vector<const Read*>> reads_by_actor;
    for (const auto& rd : reads) reads_by_actor[rd.client].push_back(&rd);
    for (auto& [a, v] : reads_by_actor)
      std::stable_sort(v.begin(), v.end(), [](const Read* x, const Read* y) { return x->at < y->at; });
    std::map<std::tuple<std::string, std::string, std::string>, std::set<std::string>> read_then_write;  // (actor, read, write) -> cases
    std::map<std::pair<std::string, std::string>, std::set<std::string>> flows;                          // (from, to) -> cases
    std::map<std::pair<std::string, std::string>, std::set<std::string>> correlations;                   // the same, from no case's record
    constexpr double kWindow = 600;
    for (const auto& [i, c] : case_of) {
      const Event& e = events[i];
      for (const Read* rd : reads_of_case[c])
        if (rd->client == e.client && rd->at <= e.at && e.at - rd->at <= kWindow)
          read_then_write[{e.actor, "read " + rd->system + " " + rd->resource, e.action}].insert(c);
      const auto rit = reads_by_actor.find(e.client);
      if (rit == reads_by_actor.end()) continue;
      const std::string to_res = e.resource_key.substr(0, e.resource_key.find('|')) + " " + e.resource_key.substr(e.resource_key.find('|') + 1);
      for (const auto& [field, v] : values[i]) {
        const std::string key = flow_key(v);
        if (key.empty()) continue;
        std::string weak;  // the latest read tied to no case that holds the value
        bool found = false;
        for (auto it = rit->second.rbegin(); it != rit->second.rend(); ++it) {  // the latest read first
          const Read* rd = *it;
          if (rd->at > e.at) continue;
          if (e.at - rd->at > kWindow) break;
          const auto f = rd->values.find(key);
          if (f == rd->values.end()) continue;
          const std::string from = rd->system + " " + rd->resource + "." + f->second;
          const auto cr = cases_of_read.find(rd);
          if (cr == cases_of_read.end()) {
            if (weak.empty()) weak = from;
            continue;
          }
          if (!cr->second.count(c)) continue;  // another case's record: not where this case's value came from
          flows[{from, to_res + "." + field}].insert(c);
          found = true;
          break;
        }
        if (!found && !weak.empty()) correlations[{weak, to_res + "." + field}].insert(c);
      }
    }
    ojson rtw = ojson::array();
    for (const auto& [k, cs] : read_then_write)
      rtw.push_back({{"actor", std::get<0>(k)}, {"read", std::get<1>(k)}, {"then", std::get<2>(k)}, {"cases", static_cast<long long>(cs.size())}});
    std::stable_sort(rtw.begin(), rtw.end(), [](const ojson& a, const ojson& b) { return a["cases"].get<long long>() > b["cases"].get<long long>(); });
    out["read_then_write"] = rtw;
    ojson vf = ojson::array();
    for (const auto& [k, cs] : flows) vf.push_back({{"from", k.first}, {"to", k.second}, {"cases", static_cast<long long>(cs.size())}});
    std::stable_sort(vf.begin(), vf.end(), [](const ojson& a, const ojson& b) { return a["cases"].get<long long>() > b["cases"].get<long long>(); });
    out["value_flows"] = vf;
    ojson vc = ojson::array();
    for (const auto& [k, cs] : correlations)
      vc.push_back({{"from", k.first}, {"to", k.second}, {"cases", static_cast<long long>(cs.size())},
                    {"strength", "weak: the same client read the value just before, from a record tied to no case"}});
    std::stable_sort(vc.begin(), vc.end(), [](const ojson& a, const ojson& b) { return a["cases"].get<long long>() > b["cases"].get<long long>(); });
    out["value_correlations"] = vc;
    out["case_total_field"] = total_field.empty() ? ojson(nullptr) : ojson(total_field);
    return out;
  };
  ojson all = ojson::array();
  std::vector<std::pair<std::string, std::map<std::string, std::string>>> done;  // earlier kinds: case name, links
  for (const auto& k : kinds) {
    std::map<std::string, std::string> linked;
    ojson w = workflow_of(k, linked);
    const auto& ids = records[k];
    for (const auto& [name, links] : done) {
      std::size_t tied = 0;
      for (const auto& id : ids) tied += links.count(k + "|" + id);
      if (!ids.empty() && tied * 2 >= ids.size()) {
        w["part_of"] = name;  // most of its records were made for that kind's cases
        break;
      }
    }
    done.emplace_back(w["case"].get<std::string>(), std::move(linked));
    all.push_back(std::move(w));
  }
  return all;
}

}  // namespace

// The processes: the workflows as the company says they are (docs/answers.md). Each kind of case is a
// process of its own, until a confirmed workflow edit says otherwise: a bridge makes one process of
// two with a step off the software between, a join one process of two without; a divide makes one
// process per part (each part's workflow derived from its own cases), a merge one of several. A
// proposed edit isn't applied, and an edit naming a workflow the model doesn't have isn't either:
// both are listed with the reason. Facts appear as declared, beside what's observed.
ojson apply_workflow_edits(const ojson& case_kinds, const json& answers, const std::map<std::string, std::vector<json>>& by_tool,
                           const std::map<std::string, std::string>& actor_of) {
  check_answers(answers);
  const ojson evidence = workflow_edit_evidence(by_tool, answers);
  std::map<std::string, const ojson*> kind_of;  // "system resource" -> its workflow
  for (const auto& k : case_kinds)
    if (k.contains("case") && k["case"].is_string()) kind_of[k["case"].get<std::string>()] = &k;
  auto name_of = [](const json& w) { return w.value("system", "") + " " + w.value("resource", ""); };
  auto main_path = [](const ojson& k) {
    return k.contains("variants") && !k["variants"].empty() ? k["variants"][0]["steps"] : ojson::array();
  };
  std::map<std::string, std::string> used;  // kind -> the edit that took it
  ojson processes = ojson::array(), not_applied = ojson::array();
  const json edits = answers.value("workflow_edits", json::array());
  for (std::size_t i = 0; i < edits.size(); ++i) {
    const json& o = edits[i];
    const ojson& ev = evidence[i];
    const std::string id = o.value("id", ""), op = o.value("op", "");
    if (o.value("status", "proposed") != "confirmed") {
      not_applied.push_back({{"id", id}, {"op", op}, {"why", "proposed: a person confirms it first"}});
      continue;
    }
    std::vector<std::string> names;
    if (op == "bridge" || op == "join") names = {name_of(o["from"]), name_of(o["to"])};
    else if (op == "divide") names = {name_of(o["workflow"])};
    else
      for (const auto& w : o["workflows"]) names.push_back(name_of(w));
    std::string why;
    for (const auto& n : names) {
      if (!kind_of.count(n)) why = n + " isn't a workflow in the model (no records with a lifecycle)";
      else if (used.count(n)) why = n + " is already in edit " + used[n];
      if (!why.empty()) break;
    }
    if (!why.empty()) {
      not_applied.push_back({{"id", id}, {"op", op}, {"why", why}});
      continue;
    }
    for (const auto& n : names) used[n] = id;
    ojson base = {{"op", op}, {"edit", id}, {"source", o.value("source", "")}, {"marked_by", o.value("marked_by", "")}, {"evidence", ev.value("evidence", "")}};
    if (ev.contains("warning")) base["warning"] = ev["warning"];
    if (op == "bridge" || op == "join") {
      const ojson& a = *kind_of[names[0]];
      const ojson& b = *kind_of[names[1]];
      ojson p = {{"name", o.value("name", names[0] + " to " + names[1])}};
      p.update(base);
      p["kinds"] = names;
      p["cases"] = ev.value("pairs", 0LL);
      ojson steps = ojson::array();
      for (const auto& st : main_path(a)) steps.push_back(st);
      if (op == "bridge") {
        std::string off = "off the software";
        if (o.contains("typical")) off += ": typically " + o["typical"].get<std::string>();
        if (ev.contains("gap")) off += " (measured median " + ev["gap"]["median"].get<std::string>() + ")";
        steps.push_back(off);
      }
      for (const auto& st : main_path(b)) steps.push_back(st);
      p["steps"] = steps;
      p["key"] = o["key"];
      if (ev.contains("gap")) p["gap"] = ev["gap"];
      processes.push_back(p);
    } else if (op == "merge") {
      ojson p = {{"name", o["name"]}};
      p.update(base);
      p["kinds"] = names;
      long long cases = 0;
      ojson places = ojson::array();
      for (const auto& n : names) {
        const long long c = (*kind_of[n]).value("cases", 0LL);
        cases += c;
        places.push_back({{"case", n}, {"cases", c}, {"steps", main_path(*kind_of[n])}});
      }
      p["cases"] = cases;
      p["places"] = places;
      processes.push_back(p);
    } else {  // divide: each part's workflow, from its own cases
      const auto parts = divide_recordings(by_tool, o);
      for (const auto& part : o["parts"]) {
        const std::string pname = part["name"].get<std::string>();
        ojson p = {{"name", pname}};
        p.update(base);
        p["kinds"] = names;
        p["by"] = o["by"];
        p["values"] = part["values"];
        const ojson derived = derive_workflows(parts.at(pname), actor_of);
        ojson wf = nullptr;
        for (const auto& k : derived)
          if (k.value("case", "") == names[0]) wf = k;
        p["cases"] = wf.is_null() ? 0LL : wf.value("cases", 0LL);
        p["steps"] = wf.is_null() ? ojson::array() : main_path(wf);
        p["workflow"] = wf;
        processes.push_back(p);
      }
    }
  }
  // Every kind no edit took: a process as observed.
  ojson out_processes = ojson::array();
  for (const auto& k : case_kinds)
    if (k.contains("case") && k["case"].is_string() && !used.count(k["case"].get<std::string>()))
      out_processes.push_back({{"name", k["case"]}, {"op", "observed"}, {"kinds", {k["case"]}}, {"cases", k.value("cases", 0LL)}, {"steps", main_path(k)}});
  for (auto& p : processes) out_processes.push_back(std::move(p));
  ojson facts = ojson::array();
  for (const auto& f : answers.value("facts", json::array()))
    facts.push_back({{"id", f.value("id", "")}, {"kind", f.value("kind", "")}, {"fact", f.value("fact", "")}, {"source", f.value("source", "")},
                     {"basis", "declared"}});
  return {{"processes", out_processes}, {"not_applied", not_applied}, {"facts", facts},
          {"rule", "a kind of case is a process until a confirmed edit in the answers file joins, bridges, divides or merges it"}};
}

ojson build_model(const ModelInputs& in) {
  if (!in.graph || !in.diagnosis) throw IrError("model: needs a graph and its diagnosis");
  const Deployment dep = load_deployment(in.deployment);
  const Graph& g = *in.graph;
  const Diagnosis& d = *in.diagnosis;

  std::map<std::string, Component> comps;
  std::vector<std::string> unit_ids;
  for (const auto& u : d.units) {
    comps[u.id].id = u.id;
    comps[u.id].frontend = u.frontend;
    unit_ids.push_back(u.id);
  }

  // Files, triggers and dependents, from the graph.
  for (const auto& n : g.nodes()) {
    const std::string u = unit_of(n.id, unit_ids);
    if (u.empty()) continue;
    if (n.loc && !n.loc->file.empty()) comps[u].files.insert((in.source_root / n.loc->file).string());
    if (n.kind == NodeKind::Step) ++comps[u].steps;
    if (n.attrs.is_object() && n.attrs.contains("trigger") && n.attrs["trigger"].is_string()) {
      comps[u].trigger = n.attrs["trigger"].get<std::string>();
    }
  }
  for (const auto& e : g.edges()) {
    const std::string from = unit_of(g.node(e.from).id, unit_ids), to = unit_of(g.node(e.to).id, unit_ids);
    if (!from.empty() && !to.empty() && from != to) comps[to].dependents.insert(from);
  }
  for (auto& [id, c] : comps) {
    if (c.trigger.empty()) c.trigger = "not in the code (started by a person or a scheduler outside it)";
  }

  // Static operations: each endpoint a component reaches, from diagnose's inventory.
  std::map<std::string, std::string> host_system;
  for (const auto& [sys, hosts] : dep.hosts) {
    for (const auto& h : hosts) host_system[h] = sys;
  }
  for (const auto& t : d.reached) {
    if (!t.id.starts_with("http:")) continue;  // tables and libraries: not operations on a system (yet)
    const std::string rest = t.id.substr(5);
    const auto slash = rest.find('/');
    const std::string host = rest.substr(0, slash);
    const std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
    const auto sit = host_system.find(host);
    const std::string system = sit == host_system.end() ? host : sit->second;
    for (const auto& u : t.uses) {
      auto& c = comps[u.unit];
      c.id = u.unit;
      const std::string endpoint = (u.method.empty() ? "?" : u.method) + " " + path;
      OpUse op;
      op.system = system;
      op.op = endpoint;
      op.endpoint = endpoint;
      op.access = access_of(endpoint, u.method);
      op.evidence.insert("static");
      op.functions.insert(u.function);
      op.static_exact = u.exact;
      auto [it, fresh] = c.ops.emplace(op.key(), op);
      if (!fresh) {
        it->second.functions.insert(u.function);
        it->second.static_exact = it->second.static_exact && u.exact;
      }
      c.static_endpoints.insert(ep_key(system, u.method, path));
    }
  }

  // Observed operations: traffic per (system, client), attributed through the deployment's runs
  // and narrowed to the components whose code reaches that endpoint.
  struct Outside {
    std::string client, who, system, op, access;
    std::vector<std::string> status_sent;
    long long calls;
    std::string key;
  };
  std::vector<Outside> outside;
  std::map<std::string, std::string> actor_of;  // "client|system|METHOD /path" -> component(s) or the client
  ojson workflows = ojson::object();     // the main kind of case's workflow (the most records)
  ojson case_kinds = ojson::array();     // every kind's, the main one first
  ojson window = ojson::array({nullptr, nullptr});
  ojson usage = nullptr;
  ojson scheduled_reads = ojson::array();
  std::set<std::string> never_ran_flows;
  // The recordings, loaded once: the operations, infer's specs and the workflows all read them.
  std::map<std::string, std::vector<json>> by_tool;
  std::size_t harness_calls = 0;
  std::vector<std::string> terms_withheld;  // systems whose terms don't allow observing them
  if (!in.recordings.empty()) {
    InferOptions load_opts;
    load_opts.recordings = in.recordings;
    {
      std::ifstream din(in.deployment);
      load_opts.deployment = nlohmann::json::parse(din, nullptr, false);
      // A deployment named but unreadable would withhold nothing (its terms unread): refused.
      if (load_opts.deployment.is_discarded()) {
        if (!in.deployment.empty()) throw IrError(in.deployment.string() + ": the deployment isn't readable JSON (its terms decide what is observed)");
        load_opts.deployment = nullptr;
      }
    }
    load_opts.withheld = &terms_withheld;
    by_tool = load_recordings(load_opts, &harness_calls);
  }
  if (!in.recordings.empty()) {
    InferOptions io;
    io.recordings = in.recordings;
    io.n8n = in.n8n;
    const InferResult inferred = infer(io, by_tool, harness_calls);
    window = inferred.observed["window"];
    if (!in.contracts.empty()) {
      UsageInputs ui;
      ui.specs = inferred.specs;
      ui.contracts = in.contracts;
      std::ifstream din(in.deployment);
      ui.deployment = nlohmann::json::parse(din, nullptr, false);
      usage = build_usage(ui);
    }
    for (const auto& f : inferred.observed["findings"]) never_ran_flows.insert(f["flow"].get<std::string>());
    for (const auto& [tool, recs] : by_tool) {
      std::map<std::string, std::vector<const json*>> by_client;  // the records grouped, not copied
      for (const auto& r : recs) {
        const json& cl = r.contains("client") ? r["client"] : json();
        by_client[cl.is_string() ? cl.get<std::string>() : "unknown"].push_back(&r);
      }
      const std::string rec_file = (in.recordings / (tool + ".jsonl")).string();
      for (const auto& [client, crecs] : by_client) {
        std::vector<std::string> candidates;
        if (const auto rit = dep.runs.find(client); rit != dep.runs.end()) {
          for (const auto& u : unit_ids) {
            for (const auto& p : rit->second) {
              if (matches(p, u)) {
                candidates.push_back(u);
                break;
              }
            }
          }
        }
        const ojson spec = learn_spec_of(crecs);
        for (const auto& [opname, o] : spec["operations"].items()) {
          const std::string endpoint = o["endpoint"].get<std::string>();
          const std::string method = endpoint.substr(0, endpoint.find(' '));
          const std::string path = endpoint.substr(endpoint.find(' ') + 1);
          OpUse op;
          op.system = tool;
          op.op = opname;
          op.endpoint = endpoint;
          op.access = access_of(opname, method);
          op.resource = o["resource"].is_string() ? o["resource"].get<std::string>() : "";
          for (const auto& s : o["status_sent"]) op.status_sent.push_back(s.get<std::string>());
          op.calls = o["calls"].get<long long>();
          op.clients.insert(client);
          for (const auto& [f, kinds] : o["request_fields"].items()) {
            (void)kinds;
            op.request_fields.insert(f);
          }
          op.evidence.insert("recorded");
          std::vector<std::string> reach;
          for (const auto& u : candidates) {
            const auto& se = comps[u].static_endpoints;
            if (se.count(ep_key(tool, method, path)) || se.count(ep_key(tool, "", path))) reach.push_back(u);
          }
          // A client the deployment says runs one component only: its traffic is that component's,
          // even where the code reader didn't find the call (a call through helpers it can't follow).
          if (reach.empty() && candidates.size() == 1) {
            reach = candidates;
            op.not_in_code = true;
            op.evidence.insert("declared");
          }
          actor_of[client + "|" + tool + "|" + endpoint] = reach.empty() ? client : join(reach, " or ");
          if (reach.empty()) {
            const auto ait = dep.actors.find(client);
            outside.push_back({client, ait == dep.actors.end() ? "" : ait->second, tool, opname, op.access,
                               op.status_sent, op.calls, op.key()});
            continue;
          }
          op.shared_client = reach.size() > 1;
          for (const auto& u : reach) {
            auto& c = comps[u];
            c.uses_declared = true;
            c.recordings.insert(rec_file);
            c.observed_endpoints.insert(ep_key(tool, method, path));
            c.observed_paths.insert(tool + "|" + path);
            c.calls += op.calls;
            auto [it, fresh] = c.ops.emplace(op.key(), op);
            if (!fresh) {  // the same operation, known from the code or from another client
              OpUse& known = it->second;
              known.calls += op.calls;
              known.clients.insert(client);
              known.evidence.insert("recorded");
              known.request_fields.insert(op.request_fields.begin(), op.request_fields.end());
              if (known.resource.empty()) known.resource = op.resource;
              known.shared_client = known.shared_client || op.shared_client;
              known.not_in_code = known.not_in_code && op.not_in_code;
            }
          }
        }
      }
    }
  }
  if (!in.recordings.empty()) {
    const auto& recs = by_tool;
    case_kinds = derive_workflows(recs, actor_of);
    if (!case_kinds.empty()) workflows = case_kinds[0];
    else workflows = {{"case", nullptr}, {"note", "no record with a lifecycle (a status set by writes) in the recordings"}};
    scheduled_reads = find_scheduled_reads(recs, dep, unit_ids, actor_of);
  }
  ojson processes = nullptr;
  if (!in.answers.empty()) {
    std::ifstream af(in.answers);
    if (!af) throw IrError(in.answers.string() + ": cannot open");
    const json answers = json::parse(af);
    processes = apply_workflow_edits(case_kinds, answers, by_tool, actor_of);
  }
  // An endpoint seen in traffic is described by what was observed on it; the static placeholder
  // (POST /jsonrpc) hands its functions to the observed operations and goes.
  for (auto& [id, c] : comps) {
    for (auto it = c.ops.begin(); it != c.ops.end();) {
      const OpUse& s = it->second;
      if (s.evidence.count("recorded") || s.evidence.size() != 1) {
        ++it;
        continue;
      }
      const std::string method = s.endpoint.substr(0, s.endpoint.find(' '));
      const std::string path = s.endpoint.substr(s.endpoint.find(' ') + 1);
      const bool seen = method == "?" ? c.observed_paths.count(s.system + "|" + path) > 0
                                      : c.observed_endpoints.count(ep_key(s.system, method, path)) > 0;
      if (!seen) {
        ++it;
        continue;
      }
      for (auto& [k, o] : c.ops) {
        if (o.evidence.count("recorded") && o.system == s.system && o.endpoint.substr(o.endpoint.find(' ') + 1) == path) {
          o.evidence.insert("static");
          o.functions.insert(s.functions.begin(), s.functions.end());
          o.static_exact = o.static_exact && s.static_exact;
        }
      }
      it = c.ops.erase(it);
    }
    c.never_ran = never_ran_flows.count(id) > 0;
  }

  // ------------------------------------------------------------------------- replaceability
  auto performers = [&](const std::string& key, const std::string& self) {
    std::vector<std::string> out;
    for (const auto& [id, c] : comps) {
      if (id != self && c.ops.count(key)) out.push_back(id);
    }
    return out;
  };
  auto describe = [](const OpUse& o) {
    std::string s = o.system + ": " + o.op;
    if (!o.status_sent.empty()) s += " (sets status " + join(o.status_sent, ", ") + ")";
    return s;
  };

  ojson components = ojson::array();
  for (auto& [id, c] : comps) {
    std::vector<const OpUse*> writes, unknown;
    for (const auto& [k, o] : c.ops) {
      if (o.access == "write") writes.push_back(&o);
      else if (o.access == "unknown") unknown.push_back(&o);
    }
    std::set<std::string> kinds;
    for (const auto& [k, o] : c.ops) {
      if (o.evidence.count("static")) kinds.insert(o.static_exact ? "exact" : "inferred");
      if (o.evidence.count("recorded")) kinds.insert("recorded");
    }
    if (c.uses_declared) kinds.insert("declared");
    std::size_t seen = 0;
    for (const auto& e : c.static_endpoints) {
      const auto bar = e.find('|');
      const auto bar2 = e.find('|', bar + 1);
      const bool no_method = bar2 == bar + 1;
      seen += c.observed_endpoints.count(e) || (no_method && c.observed_paths.count(e.substr(0, bar) + e.substr(bar2)))
                  ? 1 : 0;
    }
    const double coverage = c.static_endpoints.empty() ? 0.0 : static_cast<double>(seen) / static_cast<double>(c.static_endpoints.size());

    std::string cls, reason, condition;
    ojson properties = ojson::object();
    std::vector<std::string> evidence;
    std::set<std::string> covered_by_all;
    if (c.ops.empty()) {
      if (!c.dependents.empty()) {
        cls = "not_a_component";
        reason = "reaches no system itself; it's code used by " + join(sorted(c.dependents), ", ");
      } else {
        cls = "unknown";
        reason = "reaches no system the model can see";
      }
    } else if (c.never_ran && c.dependents.empty()) {
      cls = "independently_removable";
      reason = "never ran in the recorded window, and nothing in the code depends on it";
      evidence.push_back("no call to its trigger in the recordings, " + window[0].dump() + " to " + window[1].dump());
      kinds.erase("declared");
      kinds.insert("recorded");
    } else if (!unknown.empty() && writes.empty()) {
      cls = "unknown";
      reason = std::to_string(unknown.size()) + " operation(s) whose effect the recordings don't show";
    } else if (writes.empty()) {
      cls = "unknown";
      reason = "it only reads; what it produces goes outside the recorded systems (to people, files), so whether "
               "anyone needs it can't be seen";
    } else if (coverage < 0.5) {
      cls = "unknown";
      reason = "the recordings show " + std::to_string(seen) + " of its " + std::to_string(c.static_endpoints.size()) +
               " endpoints in use: too little to judge";
    } else {
      std::vector<std::string> unique;
      std::map<std::string, int> cover_count;
      for (const OpUse* w : writes) {
        const auto who = performers(w->key(), id);
        if (who.empty()) unique.push_back(describe(*w));
        for (const auto& p : who) cover_count[p]++;
      }
      std::vector<std::string> full;
      for (const auto& [p, n] : cover_count) {
        if (static_cast<std::size_t>(n) == writes.size()) full.push_back(p);
      }
      ojson functional = ojson::object();
      functional["unique"] = unique;
      functional["covered_by"] = full;
      properties["functional"] = functional;
      if (!unique.empty()) {
        cls = "essential";
        reason = "it does what no other component in the analysed code does: " + join(unique, "; ");
      } else {
        std::vector<std::string> by = full;
        if (by.empty()) {
          for (const auto& [p, n] : cover_count) by.push_back(p);
          reason = "every write it makes is also made by " + join(by, " and ") + " (together)";
        } else {
          reason = "every write it makes is also made by " + join(by, " or ");
        }
        covered_by_all.insert(by.begin(), by.end());
        // Two components that only cover each other: either can go, not both.
        for (const auto& o : by) {
          bool mutual = true;
          for (const auto& [k, w] : comps[o].ops) {
            if (w.access == "write" && !c.ops.count(k)) mutual = false;
          }
          if (mutual) evidence.push_back("mutual with " + o + ": each covers the other, so keep one of the two");
        }
        condition = "while " + join(by, full.empty() ? " and " : " or ") + " keep" + (by.size() == 1 ? "s" : "") + " running";
        cls = c.dependents.empty() ? "independently_removable" : "replaceable_after_dependents_change";
        if (!c.dependents.empty()) reason += "; but " + join(sorted(c.dependents), ", ") + " depend on it";
      }
      // Data equivalence: the same fields on the writes they share.
      ojson data = ojson::array();
      for (const auto& other : covered_by_all) {
        for (const OpUse* w : writes) {
          const auto oit = comps[other].ops.find(w->key());
          if (oit == comps[other].ops.end() || (w->request_fields.empty() && oit->second.request_fields.empty())) continue;
          std::vector<std::string> only_here, only_there;
          std::set_difference(w->request_fields.begin(), w->request_fields.end(), oit->second.request_fields.begin(),
                              oit->second.request_fields.end(), std::back_inserter(only_here));
          std::set_difference(oit->second.request_fields.begin(), oit->second.request_fields.end(),
                              w->request_fields.begin(), w->request_fields.end(), std::back_inserter(only_there));
          data.push_back({{"with", other}, {"operation", describe(*w)}, {"same_fields", only_here.empty() && only_there.empty()},
                          {"only_here", only_here}, {"only_there", only_there}});
        }
      }
      properties["data"] = data;
      properties["behavioural"] = "not shown: needs the same inputs replayed through both (feat/what-if)";
      ojson operational = ojson::object();
      operational["trigger"] = c.trigger;
      ojson others = ojson::object();
      for (const auto& o : covered_by_all) others[o] = comps[o].trigger;
      operational["covering_triggers"] = others;
      properties["operational"] = operational;
      for (const auto& o : outside) {
        for (const OpUse* w : writes) {
          if (o.key == w->key()) {
            evidence.push_back("also done by client '" + o.client + "', outside the analysed code" +
                               (o.who.empty() ? "" : " (" + o.who + ")") + ": " + describe(*w));
          }
        }
      }
    }
    for (const auto& [k, o] : c.ops) {
      if (o.not_in_code) {
        evidence.push_back("traffic for " + describe(o) + " is this component's because the deployment says its client runs "
                           "nothing else; the code reader didn't find the call (through helpers it can't follow)");
      }
      if (o.shared_client) {
        evidence.push_back("traffic for " + describe(o) + " comes from a client that runs several components: "
                           "attributed to each whose code reaches the endpoint");
      }
    }

    std::set<std::string> inputs = c.files;
    inputs.insert(c.recordings.begin(), c.recordings.end());
    if (cls == "not_a_component") {  // the conclusion is about who uses it: their code is an input too
      for (const auto& dpt : c.dependents) inputs.insert(comps[dpt].files.begin(), comps[dpt].files.end());
    }
    if (c.uses_declared) inputs.insert(in.deployment.string());

    ojson ops = ojson::array();
    for (const auto& [k, o] : c.ops) {
      ojson j = ojson::object();
      j["system"] = o.system;
      j["operation"] = o.op;
      j["access"] = o.access;
      if (!o.resource.empty()) j["resource"] = o.resource;
      if (!o.status_sent.empty()) j["sets_status"] = o.status_sent;
      j["calls_seen"] = o.calls;
      j["evidence"] = sorted(o.evidence);
      j["functions"] = sorted(o.functions);
      ops.push_back(j);
    }
    ojson repl = ojson::object();
    repl["class"] = cls;
    repl["reason"] = reason;
    if (!condition.empty()) repl["condition"] = condition;
    if (!properties.empty()) repl["properties"] = properties;
    repl["confidence"] = weakest(kinds);
    repl["evidence_kinds"] = sorted(kinds);
    if (!evidence.empty()) repl["evidence"] = evidence;
    ojson comp = ojson::object();
    comp["id"] = id;
    comp["frontend"] = c.frontend;
    comp["trigger"] = c.trigger;
    comp["calls_seen"] = c.calls;
    comp["endpoint_coverage"] = static_cast<double>(static_cast<long long>(coverage * 1000.0 + 0.5)) / 1000.0;
    comp["dependents"] = sorted(c.dependents);
    comp["operations"] = ops;
    comp["replaceability"] = repl;
    for (const auto& [pattern, what] : dep.built)
      if (matches(pattern, id)) {
        comp["built"] = what;  // a service an earlier stage built: the loop back learns it like any other
        break;
      }
    comp["inputs"] = inputs_json(inputs);
    components.push_back(comp);
  }

  // Systems: what each holds and who reads or writes it.
  ojson systems = ojson::array();
  for (const auto& [sys, hosts] : dep.hosts) {
    std::map<std::string, std::pair<std::set<std::string>, std::set<std::string>>> res;  // resource -> writers, readers
    for (const auto& [id, c] : comps) {
      for (const auto& [k, o] : c.ops) {
        if (o.system != sys || o.resource.empty()) continue;
        (o.access == "write" ? res[o.resource].first : res[o.resource].second).insert(id);
      }
    }
    const auto rit = dep.regulated.find(sys);
    ojson resources = ojson::object();
    for (const auto& [r, wr] : res) {
      resources[r] = {{"writers", sorted(wr.first)}, {"readers", sorted(wr.second)},
                      {"regulated", rit != dep.regulated.end() && rit->second.count(r) > 0}};
    }
    ojson repl = ojson::object();
    if (rit != dep.regulated.end() && !rit->second.empty()) {
      repl["class"] = "essential";
      repl["reason"] = "holds regulated records (" + join(sorted(rit->second), ", ") + "), declared in the deployment";
      repl["confidence"] = "declared";
    } else {
      repl["class"] = "unknown";
      repl["reason"] = "a tool's replaceability needs its full behaviour spec (optum infer) set against what would "
                       "replace it; not decided from the glue alone";
      repl["confidence"] = "none";
    }
    std::set<std::string> inputs = {in.deployment.string()};
    if (!in.recordings.empty() && fs::exists(in.recordings / (sys + ".jsonl"))) inputs.insert((in.recordings / (sys + ".jsonl")).string());
    ojson s = ojson::object();
    s["name"] = sys;
    s["hosts"] = hosts;
    s["resources"] = resources;
    s["replaceability"] = repl;
    s["inputs"] = inputs_json(inputs);
    systems.push_back(s);
  }

  ojson unattributed = ojson::array();
  for (const auto& o : outside) {
    ojson u = ojson::object();
    u["client"] = o.client;
    if (!o.who.empty()) u["who"] = o.who;
    u["system"] = o.system;
    u["operation"] = o.op;
    u["access"] = o.access;
    if (!o.status_sent.empty()) u["sets_status"] = o.status_sent;
    u["calls"] = o.calls;
    unattributed.push_back(u);
  }


  // ---------------------------------------------------------------------------- capabilities
  //
  // What the business gets done, matched by structural signatures (what is done to which data,
  // tied to the case), never by names. A component can implement several, or part of one; most
  // code matches none, and that's fine.
  ojson capabilities = ojson::array();
  std::map<std::string, std::vector<std::string>> caps_of;  // component -> capability names
  // Per kind of case (orders' billing, tickets' lifecycle...), the main kind first.
  for (const auto& wf : case_kinds) {
    if (!wf.contains("case") || !wf["case"].is_string()) continue;
    const std::string case_name = wf["case"].get<std::string>();
    const std::string case_system = case_name.substr(0, case_name.find(' '));
    const std::string case_resource = case_name.substr(case_name.find(' ') + 1);
    const ojson& by_actor = wf["by_actor"];
    const long long all_cases = wf["cases"].get<long long>();
    // An actor is a component, or "a or b" when the traffic can't tell which of several it was.
    auto is_actor_of = [](const std::string& actor, const std::string& comp) {
      bool mine = actor == comp;
      for (std::size_t pos = 0; !mine && (pos = actor.find(comp, pos)) != std::string::npos; ++pos) {
        const bool start = pos == 0 || actor.compare(pos - 4, 4, " or ") == 0;
        const bool end = pos + comp.size() == actor.size() || actor.compare(pos + comp.size(), 4, " or ") == 0;
        mine = start && end;
      }
      return mine;
    };
    auto actions_of = [&](const std::string& comp) {
      std::map<std::string, long long> acts;  // action -> cases
      for (const auto& [actor, a] : by_actor.items()) {
        if (!is_actor_of(actor, comp)) continue;
        for (const auto& [act, n] : a.items()) acts[act] = std::max(acts[act], n.get<long long>());
      }
      return acts;
    };
    auto regulated = [&](const std::string& resource) {
      for (const auto& [sys, rs] : dep.regulated) {
        if (rs.count(resource)) return sys;
      }
      return std::string();
    };
    struct Impl {
      std::string component;
      std::vector<std::string> covers, evidence;
      long long cases = 0;
      ojson amounts = ojson();  // billing: how the created records' amounts compare with the cases' totals
    };
    // Amount agreement for the records an actor (or component) created in a resource, per case.
    // A case counts as agreeing or disagreeing only when it got one record, whose amount and the
    // case's total are both observable; everything else is "not observable".
    auto amount_agreement = [&](const std::string& comp, const std::string& res) {
      std::map<std::string, std::vector<const ojson*>> per_case;
      if (wf.contains("created_records")) {
        for (const auto& cr : wf["created_records"]) {
          if (cr["resource"] == res && is_actor_of(cr["actor"].get<std::string>(), comp)) per_case[cr["case"].get<std::string>()].push_back(&cr);
        }
      }
      long long agree = 0, disagree = 0, unseen = 0;
      ojson differs = ojson::array();
      for (const auto& [c, recs] : per_case) {
        const ojson& r = *recs[0];
        if (recs.size() != 1 || r["agree"].is_null()) ++unseen;
        else if (r["agree"].get<bool>()) ++agree;
        else {
          ++disagree;
          differs.push_back({{"case", c}, {"case_total", r["case_total"]}, {"record_amount", r["record_amount"]}});
        }
      }
      ojson j = ojson::object();
      j["of"] = static_cast<long long>(per_case.size());
      j["agree"] = agree;
      j["disagree"] = disagree;
      j["not_observable"] = unseen;
      if (!differs.empty()) j["disagreements"] = differs;
      return j;
    };
    auto amount_sentence = [&](const ojson& a) {
      if (a["agree"].get<long long>() + a["disagree"].get<long long>() == 0) return std::string("amounts not observable");
      std::string t = "amounts agree in " + std::to_string(a["agree"].get<long long>()) + " of " + std::to_string(a["of"].get<long long>()) + " cases";
      if (a["not_observable"].get<long long>()) t += " (" + std::to_string(a["not_observable"].get<long long>()) + " not observable)";
      return t;
    };
    std::map<std::string, std::vector<Impl>> found;
    for (const auto& [id, c] : comps) {
      if (c.ops.empty()) continue;
      const auto acts = actions_of(id);
      // Case lifecycle: it sets the case's status.
      std::set<std::string> statuses;
      for (const auto& [k, o] : c.ops) {
        if (o.system == case_system && o.resource == case_resource) statuses.insert(o.status_sent.begin(), o.status_sent.end());
      }
      if (!statuses.empty()) {
        Impl im{id, {}, {}, 0};
        for (const auto& st : statuses) {
          im.covers.push_back("sets status " + st);
          const auto it = acts.find("set status " + st);
          if (it != acts.end()) im.cases = std::max(im.cases, it->second);
        }
        im.evidence.push_back("writes the " + case_name + " status (" + join(sorted(statuses), ", ") + ")");
        found[case_resource + " lifecycle"].push_back(im);
      }
      // Billing: it creates, for each case, a record of a regulated resource in another system.
      // Synchronisation: it reads the case's system and writes linked records into another one.
      bool reads_case_system = false;
      for (const auto& [k, o] : c.ops) reads_case_system |= o.system == case_system && o.access == "read";
      for (const auto& [act, n] : acts) {
        if (!act.starts_with("create ")) continue;
        const std::string res = act.substr(7);
        std::string sys;
        for (const auto& [k, o] : c.ops) {
          if (o.resource == res) sys = o.system;
        }
        if (sys.empty() || sys == case_system) continue;
        if (regulated(res) == sys) {
          Impl im{id, {"creates " + res + " per " + case_resource.substr(0, case_resource.size() - (case_resource.ends_with("s") ? 1 : 0))}, {}, n};
          for (const auto& [a2, n2] : acts) {
            if (a2 != act && a2.ends_with(" " + res)) im.covers.push_back(a2.substr(0, a2.size() - res.size() - 1) + " " + res);
          }
          im.evidence.push_back(res + " records created and linked to " + std::to_string(n) + " " + case_resource +
                                ", in " + sys + ", where " + res + " is declared regulated");
          im.amounts = amount_agreement(id, res);
          im.evidence.push_back(amount_sentence(im.amounts));
          found["billing"].push_back(im);
        }
        if (reads_case_system) {
          Impl im{id, {"reads " + case_system, "writes " + sys + " " + res}, {}, n};
          im.evidence.push_back("reads " + case_system + " and creates " + sys + " " + res + " for " + std::to_string(n) +
                                " " + case_resource);
          found[case_system + " → " + sys + " synchronisation"].push_back(im);
        }
      }
      // Customer records: it writes a record that carries an email address (a person's record).
      for (const auto& [k, o] : c.ops) {
        if (o.access != "write" || o.system == case_system) continue;
        bool email = false;
        for (const auto& f : o.request_fields) email |= last_name(f).find("email") != std::string::npos;
        if (email && o.op.ends_with(".create")) {
          found["customer records"].push_back({id, {"creates " + o.resource}, {o.system + ": " + o.op + " with an email field"}, 0});
        }
      }
      // Reporting: it only reads, and what it produces leaves the recorded systems.
      bool any_write = false;
      for (const auto& [k, o] : c.ops) any_write |= o.access != "read";
      if (!any_write && !c.never_ran) {
        found["reporting"].push_back({id, {"reads " + c.ops.begin()->second.system}, {"reads only; its output goes to people or files"}, 0});
      }
    }
    static const std::map<std::string, std::string> signature_of = {
        {"billing", "creates, for each case, a record of a regulated resource in another system"},
        {"customer records", "creates records carrying an email address (a person's record)"},
        {"reporting", "only reads; what it produces leaves the recorded systems"}};
    // Implementations outside the analysed code: actors in the traffic that are not components (a
    // client, the owned service, the driver) but whose observed actions match a signature. Only
    // signatures decidable from the actions observed per case can apply (billing, the case
    // lifecycle); the others need the code's reads or fields.
    std::map<std::string, ojson> outside_of;
    for (const auto& [actor, a] : by_actor.items()) {
      bool component = false;
      for (const auto& [id, c] : comps) component = component || is_actor_of(actor, id);
      if (component) continue;
      const auto dit = dep.actors.find(actor);
      const std::string who = dit == dep.actors.end() || dit->second.empty() ? "not declared" : dit->second;
      std::map<std::string, long long> acts;
      for (const auto& [act, n] : a.items()) acts[act] = n.get<long long>();
      std::set<std::string> statuses;
      long long status_cases = 0;
      for (const auto& [act, n] : acts) {
        if (act.starts_with("set status ")) {
          statuses.insert(act.substr(11));
          status_cases = std::max(status_cases, n);
        }
        if (!act.starts_with("create ")) continue;
        const std::string res = act.substr(7);
        const std::string sys = regulated(res);
        if (sys.empty() || sys == case_system) continue;
        ojson o = ojson::object();
        o["actor"] = actor;
        o["who"] = who;
        ojson covers = ojson::array();
        covers.push_back("creates " + res + " per " + case_resource.substr(0, case_resource.size() - (case_resource.ends_with("s") ? 1 : 0)));
        for (const auto& [a2, n2] : acts) {
          if (a2 != act && a2.ends_with(" " + res)) covers.push_back(a2.substr(0, a2.size() - res.size() - 1) + " " + res);
        }
        o["covers"] = covers;
        o["cases"] = n;
        o["amounts"] = amount_agreement(actor, res);
        o["evidence"] = res + " records created and linked to " + std::to_string(n) + " " + case_resource + ", in " + sys +
                        ", observed in the traffic only; " + amount_sentence(o["amounts"]);
        if (!outside_of.count("billing")) outside_of["billing"] = ojson::array();
        outside_of["billing"].push_back(o);
        found["billing"];  // the capability exists even if no analysed component implements it
      }
      if (!statuses.empty()) {
        ojson o = ojson::object();
        o["actor"] = actor;
        o["who"] = who;
        ojson covers = ojson::array();
        for (const auto& st : statuses) covers.push_back("sets status " + st);
        o["covers"] = covers;
        o["cases"] = status_cases;
        o["evidence"] = "sets the " + case_name + " status, observed in the traffic only";
        const std::string lifecycle = case_resource + " lifecycle";
        if (!outside_of.count(lifecycle)) outside_of[lifecycle] = ojson::array();
        outside_of[lifecycle].push_back(o);
        found[lifecycle];
      }
    }
    for (const auto& [name, impls] : found) {
      ojson cap = ojson::object();
      cap["name"] = name;
      const auto sit = signature_of.find(name);
      cap["signature"] = sit != signature_of.end() ? sit->second
                         : name.ends_with("lifecycle") ? "sets the status of the case (" + case_name + ")"
                                                       : "reads the case's system and writes linked records into another";
      ojson im_json = ojson::array();
      for (const auto& im : impls) {
        ojson j = ojson::object();
        j["component"] = im.component;
        j["covers"] = im.covers;
        if (im.cases) j["cases"] = im.cases;
        if (!im.amounts.is_null()) j["amounts"] = im.amounts;
        j["evidence"] = im.evidence;
        im_json.push_back(j);
        caps_of[im.component].push_back(name);
      }
      cap["implementations"] = im_json;
      if (outside_of.count(name)) cap["outside_the_code"] = outside_of[name];
      cap["case"] = case_name;
      cap["of_cases"] = all_cases;
      capabilities.push_back(cap);
    }
  }
  for (auto& comp : components) {
    const auto it = caps_of.find(comp["id"].get<std::string>());
    comp["capabilities"] = it == caps_of.end() ? std::vector<std::string>{} : it->second;
  }

  // Simplicity, measured (Optum-concept.md 3.4): the figures a stage is reported by, before and after.
  SimplicityInputs si;
  si.components = components;
  for (const auto& [id, c] : comps) {
    si.files[id].assign(c.files.begin(), c.files.end());
    if (c.steps) si.steps[id] = c.steps;
  }
  si.deployment = in.deployment;
  si.recordings = in.recordings;
  si.window = window;

  ojson m = ojson::object();
  m["model_version"] = "0.1";
  m["source"] = g.source;
  m["window"] = window;
  m["components"] = components;
  m["systems"] = systems;
  m["outside_the_code"] = unattributed;
  m["scheduled_reads"] = scheduled_reads;
  m["workflows"] = workflows;
  m["case_kinds"] = case_kinds;
  if (!processes.is_null()) m["processes"] = processes;
  {
    // The terms (docs/plans/ip-clean-room.md): recordings withheld, and systems whose terms nobody recorded.
    ojson t = ojson::object();
    t["withheld"] = terms_withheld;
    ojson unread = ojson::array();
    std::ifstream din(in.deployment);
    const json depj = json::parse(din, nullptr, false);
    if (depj.is_object() && depj.contains("systems"))
      for (const auto& [name, sys] : depj["systems"].items())
        if (!sys.contains("retired") && terms_for(depj, name, "observe") == "not recorded") unread.push_back(name);
    t["not_recorded"] = unread;
    t["rule"] = "a system's terms are read before it is observed; observe, export and probe each allowed, forbidden or unclear (unclear counts as forbidden)";
    m["terms"] = t;
  }
  m["capabilities"] = capabilities;
  m["simplicity"] = build_simplicity(si);
  if (!usage.is_null()) m["usage"] = usage;
  m["classes"] = {
      {"independently_removable", "nothing depends on it, and it never ran or everything it writes is also written by another component (the condition says which must stay)"},
      {"replaceable_after_dependents_change", "covered like the above, but other components depend on it and must change first"},
      {"essential", "it does something no other analysed component does, or holds regulated records"},
      {"not_a_component", "code used by components, reaching no system itself"},
      {"unknown", "the evidence doesn't cover enough of what it does to say; the reason says what's missing"}};
  m["confidence_rule"] = "the weakest evidence kind a conclusion needs: inferred < declared < recorded, exact";
  return m;
}

std::string model_markdown(const ojson& m) {
  std::ostringstream s;
  s << "# What each component does, and whether it could go\n\n";
  s << "Code: " << m["source"].get<std::string>() << ". Traffic: " << m["window"][0].dump() << " to "
    << m["window"][1].dump() << ".\n\n";
  s << "| Component | Class | Why | Confidence |\n|---|---|---|---|\n";
  for (const auto& c : m["components"]) {
    const auto& r = c["replaceability"];
    std::string why = r["reason"].get<std::string>();
    if (r.contains("condition")) why += " (" + r["condition"].get<std::string>() + ")";
    s << "| `" << c["id"].get<std::string>() << "` | " << r["class"].get<std::string>() << " | " << why << " | "
      << r["confidence"].get<std::string>() << " |\n";
  }
  s << "\n| System | Class | Why |\n|---|---|---|\n";
  for (const auto& sys : m["systems"]) {
    const auto& r = sys["replaceability"];
    s << "| " << sys["name"].get<std::string>() << " | " << r["class"].get<std::string>() << " | "
      << r["reason"].get<std::string>() << " |\n";
  }
  if (m.contains("capabilities") && !m["capabilities"].empty()) {
    s << "\n## Capabilities\n\n| Capability | Implemented by | Covers |\n|---|---|---|\n";
    for (const auto& c : m["capabilities"]) {
      for (const auto& im : c["implementations"]) {
        std::string covers;
        for (const auto& x : im["covers"]) covers += (covers.empty() ? "" : ", ") + x.get<std::string>();
        s << "| " << c["name"].get<std::string>() << " | `" << im["component"].get<std::string>() << "` | " << covers
          << (im.contains("cases") ? " (" + im["cases"].dump() + " cases)" : "") << " |\n";
      }
    }
  }
  if (m.contains("capabilities")) {
    bool header = false;
    for (const auto& c : m["capabilities"]) {
      if (!c.contains("outside_the_code")) continue;
      if (!header) s << "\nImplementations outside the analysed code (observed in the traffic only):\n\n";
      header = true;
      for (const auto& o : c["outside_the_code"]) {
        std::string covers;
        for (const auto& x : o["covers"]) covers += (covers.empty() ? "" : ", ") + x.get<std::string>();
        s << "- " << c["name"].get<std::string>() << ": `" << o["actor"].get<std::string>() << "` (" << o["who"].get<std::string>() << "): "
          << covers << " (" << o["cases"].dump() << " cases)\n";
      }
    }
  }
  // Every kind of case (a model saved before there were kinds: its one workflow).
  ojson kinds = m.contains("case_kinds") && !m["case_kinds"].empty() ? m["case_kinds"] : ojson::array();
  if (kinds.empty() && m.contains("workflows") && m["workflows"].contains("cases")) kinds.push_back(m["workflows"]);
  for (const auto& w : kinds) {
    s << "\n## Workflow: " << w["case"].get<std::string>() << " (" << w["cases"].dump() << " cases"
      << (w.contains("part_of") ? "; made for " + w["part_of"].get<std::string>() + " cases" : std::string()) << ")\n\n";
    s << "Most common paths:\n\n";
    for (std::size_t k = 0; k < w["variants"].size() && k < 3; ++k) {
      const auto& v = w["variants"][k];
      std::string steps;
      for (const auto& st : v["steps"]) steps += (steps.empty() ? "" : " → ") + st.get<std::string>();
      s << "- " << v["cases"].dump() << " cases: " << steps << "\n";
    }
    if (w.contains("read_then_write") && !w["read_then_write"].empty()) {
      s << "\nRead, then written (by the same actor, within 10 minutes, for the same case):\n\n";
      for (std::size_t k = 0; k < w["read_then_write"].size() && k < 6; ++k) {
        const auto& x = w["read_then_write"][k];
        s << "- " << x["actor"].get<std::string>() << ": " << x["read"].get<std::string>() << " → " << x["then"].get<std::string>() << " ("
          << x["cases"].dump() << " cases)\n";
      }
    }
    if (w.contains("value_flows") && !w["value_flows"].empty()) {
      s << "\nValues carried from a read into a write:\n\n";
      for (std::size_t k = 0; k < w["value_flows"].size() && k < 8; ++k) {
        const auto& x = w["value_flows"][k];
        s << "- " << x["from"].get<std::string>() << " → " << x["to"].get<std::string>() << " (" << x["cases"].dump() << " cases)\n";
      }
    }
    s << "\n| From | To | Cases | Median time |\n|---|---|---|---|\n";
    for (std::size_t k = 0; k < w["transitions"].size() && k < 12; ++k) {
      const auto& t = w["transitions"][k];
      s << "| " << t["from"].get<std::string>() << " | " << t["to"].get<std::string>() << " | " << t["cases"].dump()
        << " | " << t["median_seconds"].dump() << " s |\n";
    }
  }
  if (m.contains("processes")) {
    const auto& pr = m["processes"];
    s << "\n## Processes (with the answers file's confirmed edits)\n\n";
    for (const auto& p : pr["processes"]) {
      std::string steps;
      const ojson psteps = p.value("steps", ojson::array());
      for (const auto& st : psteps) steps += (steps.empty() ? "" : " → ") + st.get<std::string>();
      s << "- **" << p["name"].get<std::string>() << "** (" << p["op"].get<std::string>()
        << (p.contains("edit") ? ", edit " + p["edit"].get<std::string>() + ", from " + p["source"].get<std::string>() : std::string()) << "): "
        << p["cases"].dump() << " cases" << (steps.empty() ? "" : ": " + steps) << "\n";
      if (p.contains("places"))
        for (const auto& pl : p["places"]) s << "  - in " << pl["case"].get<std::string>() << ": " << pl["cases"].dump() << " cases\n";
      if (p.contains("warning")) s << "  - warning: " << p["warning"].get<std::string>() << "\n";
    }
    for (const auto& n : pr["not_applied"]) s << "- not applied: " << n["op"].get<std::string>() << " " << n["id"].get<std::string>() << ": " << n["why"].get<std::string>() << "\n";
    if (!pr["facts"].empty()) {
      s << "\nDeclared facts (not observed):\n\n";
      for (const auto& f : pr["facts"]) s << "- " << f["fact"].get<std::string>() << " (" << f["source"].get<std::string>() << ")\n";
    }
  }
  if (!m["outside_the_code"].empty()) {
    s << "\nTraffic from outside the analysed code: ";
    std::map<std::string, long long> by;
    for (const auto& o : m["outside_the_code"]) by[o["client"].get<std::string>()] += o["calls"].get<long long>();
    bool first = true;
    for (const auto& [c, n] : by) {
      s << (first ? "" : ", ") << c << " (" << n << " calls)";
      first = false;
    }
    s << ".\n";
  }
  if (m.contains("simplicity")) s << simplicity_markdown(m["simplicity"]);
  if (m.contains("usage")) s << usage_markdown(m["usage"]);
  return s.str();
}

ojson check_model(const ojson& model, const fs::path& base) {
  ojson stale = ojson::array();
  long long fresh = 0;
  auto check = [&](const ojson& subject, const std::string& name) {
    std::vector<std::string> changed;
    for (const auto& i : subject["inputs"]) {
      fs::path p = i["path"].get<std::string>();
      if (p.is_relative()) p = base / p;
      if (content_hash(p) != i["hash"].get<std::string>()) changed.push_back(i["path"].get<std::string>());
    }
    if (changed.empty()) ++fresh;
    else stale.push_back({{"subject", name}, {"changed", changed}});
  };
  for (const auto& c : model["components"]) check(c, c["id"].get<std::string>());
  for (const auto& s : model["systems"]) check(s, "system " + s["name"].get<std::string>());
  if (model.contains("simplicity")) {
    for (const auto& f : model["simplicity"]["figures"]) check(f, "simplicity: " + f["name"].get<std::string>());
  }
  ojson out = ojson::object();
  out["stale"] = stale;
  out["fresh"] = fresh;
  return out;
}

}  // namespace optum
