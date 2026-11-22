#include "optum/usage.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "optum/ir.hpp"

namespace optum {
namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;
namespace fs = std::filesystem;

double share(std::size_t used, std::size_t offered) {
  return offered ? std::round(1000.0 * static_cast<double>(used) / static_cast<double>(offered)) / 10.0 : 0.0;
}

// The name a field is known by: its first segment (billing in billing.email, line_items in
// line_items[].product_id; where[0][value] stays a query key, not a field).
std::string field_head(const std::string& f) {
  const auto cut = f.find_first_of(".[");
  return cut == std::string::npos ? f : f.substr(0, cut);
}

std::vector<std::string> segments(const std::string& path) {
  std::vector<std::string> out;
  std::size_t start = 0;
  while (start <= path.size()) {
    const auto end = std::min(path.find('/', start), path.size());
    if (end > start) out.push_back(path.substr(start, end - start));
    start = end + 1;
  }
  return out;
}

struct ContractOp {
  std::string method, path, resource;
};

// The kind of record an offered operation is about: an RPC's model, or the first path segment that
// names one of the kinds the description offers.
std::string resource_of(const std::string& method, const std::string& path, const std::set<std::string>& kinds) {
  if (method == "rpc" || path.rfind("rpc ", 0) == 0) {
    const std::string m = path.substr(path.find(' ') + 1);
    const auto dot = m.rfind('.');
    return dot == std::string::npos ? m : m.substr(0, dot);
  }
  for (const auto& s : segments(path))
    if (kinds.count(s)) return s;
  return "";
}

// Does a recorded operation ("GET /wp-json/wc/v3/orders/{}", "rpc res.partner.search") match an
// offered one? The same method, and the same path, or a path that ends with the offered one (a
// description written without the service's base path).
bool matches(const std::string& rec_key, const ContractOp& c) {
  if (c.method == "rpc") return rec_key == c.path;
  const auto sp = rec_key.find(' ');
  if (sp == std::string::npos || rec_key.substr(0, sp) != c.method) return false;
  const std::string p = rec_key.substr(sp + 1);
  return p == c.path || (p.size() > c.path.size() && p.compare(p.size() - c.path.size(), c.path.size(), c.path) == 0 &&
                         p[p.size() - c.path.size() - 1] != '{');
}

}  // namespace

ojson build_usage(const UsageInputs& in) {
  ojson services = ojson::array(), without = ojson::array();
  for (const auto& [tool, spec] : in.specs) {
    const fs::path file = in.contracts / (tool + ".json");
    if (!fs::exists(file)) {
      // Only a service the company pays for is missing something: its own services and glue offer
      // nothing to measure against.
      const json sys = in.deployment.contains("systems") && in.deployment["systems"].contains(tool) ? in.deployment["systems"][tool] : json();
      if (sys.is_object() && sys.value("subscription", false)) without.push_back(tool);
      continue;
    }
    std::ifstream f(file);
    json c;
    try {
      c = json::parse(f);
    } catch (const json::exception& e) {
      throw IrError(file.string() + ": invalid JSON: " + e.what());
    }
    if (!c.contains("operations") || !c["operations"].is_array() || !c.contains("resources") || !c["resources"].is_object())
      throw IrError(file.string() + ": a description needs \"operations\" (a list) and \"resources\" (an object)");

    std::set<std::string> kinds;
    for (const auto& [k, v] : c["resources"].items()) kinds.insert(k);
    std::vector<ContractOp> offered;
    for (const auto& o : c["operations"]) {
      const std::string m = o.value("method", ""), p = o.value("path", "");
      offered.push_back({m, p, resource_of(m, p, kinds)});
    }

    std::set<std::size_t> ops_used;
    std::set<std::string> kinds_used;
    std::map<std::string, std::set<std::string>> fields_sent;  // kind -> field heads sent in bodies
    std::map<std::string, std::set<std::string>> queried;      // kind -> query keys (a field only if it names one)
    long long calls = 0, calls_outside = 0;
    ojson outside = ojson::array();
    const ojson& ops = spec.contains("operations") ? spec["operations"] : ojson::object();
    for (const auto& [key, op] : ops.items()) {
      const long long n = op.value("calls", 0LL);
      calls += n;
      bool hit = false;
      for (std::size_t i = 0; i < offered.size(); ++i) {
        if (!matches(key, offered[i])) continue;
        hit = true;
        ops_used.insert(i);
        if (offered[i].resource.empty()) continue;
        kinds_used.insert(offered[i].resource);
        auto& sent = fields_sent[offered[i].resource];
        // request_fields: {field: [types]} (a list in older specs); query: [names].
        if (op.contains("request_fields") && op["request_fields"].is_object())
          for (const auto& [fld, types] : op["request_fields"].items()) sent.insert(field_head(fld));
        else if (op.contains("request_fields") && op["request_fields"].is_array())
          for (const auto& fld : op["request_fields"])
            if (fld.is_string()) sent.insert(field_head(fld.get<std::string>()));
        if (op.contains("query") && op["query"].is_array())
          for (const auto& q : op["query"])
            if (q.is_string()) queried[offered[i].resource].insert(field_head(q.get<std::string>()));
      }
      if (!hit) {
        calls_outside += n;
        outside.push_back({{"operation", key}, {"calls", n}});
      }
    }

    ojson per_kind = ojson::array();
    for (const auto& k : kinds_used) {
      std::set<std::string> offered_fields;
      for (const auto& x : c["resources"][k].value("fields", json::array())) offered_fields.insert(x.get<std::string>());
      std::set<std::string> used_set;
      std::vector<std::string> extra;
      for (const auto& s : fields_sent[k]) {
        if (offered_fields.count(s)) used_set.insert(s);
        else extra.push_back(s);
      }
      for (const auto& q : queried[k])  // ?status=completed filters by a field; ?per_page= is the API's own
        if (offered_fields.count(q)) used_set.insert(q);
      const std::vector<std::string> used(used_set.begin(), used_set.end());
      per_kind.push_back({{"kind", k},
                          {"fields_offered", offered_fields.size()},
                          {"fields_used", used.size()},
                          {"share", share(used.size(), offered_fields.size())},
                          {"used", used},
                          {"sent_but_not_described", extra}});
    }

    const json sys = in.deployment.contains("systems") && in.deployment["systems"].contains(tool) ? in.deployment["systems"][tool] : json();
    ojson price = nullptr;
    if (sys.is_object() && sys.contains("monthly") && sys["monthly"].is_number())
      price = {{"monthly", sys["monthly"]}, {"basis", sys.value("price_basis", std::string("declared"))}};

    services.push_back({{"system", tool},
                        {"description", c.value("source", file.filename().string())},
                        {"kinds_of_record", {{"offered", kinds.size()},
                                             {"used", kinds_used.size()},
                                             {"share", share(kinds_used.size(), kinds.size())},
                                             {"used_list", std::vector<std::string>(kinds_used.begin(), kinds_used.end())}}},
                        {"operations", {{"offered", offered.size()}, {"used", ops_used.size()}, {"share", share(ops_used.size(), offered.size())}}},
                        {"fields_by_kind", per_kind},
                        {"calls", calls},
                        {"calls_outside_the_description", calls_outside},
                        {"outside_the_description", outside},
                        {"price", price},
                        {"evidence", {"observed", "published description"}}});
  }
  std::stable_sort(services.begin(), services.end(), [](const ojson& a, const ojson& b) {
    return a["kinds_of_record"]["share"].get<double>() < b["kinds_of_record"]["share"].get<double>();
  });
  return {{"rules",
           "what the recordings show the company doing (Optum's own harness left out), against what each service "
           "publishes that it offers. A kind of record is used if any operation on it is called; an operation if it is "
           "called; a field if the company sends it (in a body or a query): fields only received don't count, since a "
           "response carries every field whether anyone looks at it or not. Raw numbers: the company decides."},
          {"services", services},
          {"without_a_description", without},
          {"note", "paid services only are listed without a description; a description may not list every operation "
                   "(Odoo's model list doesn't describe each model's own actions, such as account.move.action_post): "
                   "those calls are counted apart, as outside the description"}};
}

std::string usage_markdown(const ojson& u) {
  std::ostringstream md;
  md << "\n## How much of each service is used\n\n" << u["rules"].get<std::string>() << "\n\n"
     << "| Service | Kinds of record used | Operations used | Calls | Price a month |\n|---|---|---|---|---|\n";
  for (const auto& s : u["services"]) {
    const auto& k = s["kinds_of_record"];
    const auto& o = s["operations"];
    md << "| " << s["system"].get<std::string>() << " | " << k["used"].dump() << " of " << k["offered"].dump() << " ("
       << k["share"].dump() << "%) | " << o["used"].dump() << " of " << o["offered"].dump() << " (" << o["share"].dump() << "%) | "
       << s["calls"].dump() << " | "
       << (s["price"].is_object() ? s["price"]["monthly"].dump() + " (" + s["price"]["basis"].get<std::string>() + ")" : "not declared")
       << " |\n";
  }
  for (const auto& s : u["services"]) {
    if (s["fields_by_kind"].empty()) continue;
    md << "\n**" << s["system"].get<std::string>() << "**: ";
    bool first = true;
    for (const auto& k : s["fields_by_kind"]) {
      md << (first ? "" : "; ") << k["kind"].get<std::string>() << ": " << k["fields_used"].dump() << " of "
         << k["fields_offered"].dump() << " fields sent (" << k["share"].dump() << "%)";
      first = false;
    }
    md << ".";
    if (s["calls_outside_the_description"].get<long long>() > 0)
      md << " " << s["calls_outside_the_description"].dump() << " calls to operations its description doesn't list.";
    md << "\n";
  }
  if (!u["without_a_description"].empty()) {
    md << "\nNo published description given for these paid services: ";
    bool first = true;
    for (const auto& t : u["without_a_description"]) {
      md << (first ? "" : ", ") << t.get<std::string>();
      first = false;
    }
    md << ".\n";
  }
  return md.str();
}

}  // namespace optum
