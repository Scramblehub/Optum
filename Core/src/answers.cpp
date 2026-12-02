#include "optum/answers.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>
#include <sstream>

#include "optum/infer.hpp"
#include "optum/ir.hpp"
#include "optum/retention.hpp"

namespace optum {
namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

std::string str(const json& j, const char* k) {
  return j.is_object() && j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : std::string();
}

std::string id_text(const json& v) {
  if (v.is_string()) return v.get<std::string>();
  if (v.is_number_integer()) return v.dump();
  return "";
}

// A path's ids as {}: /api/parts/17 -> /api/parts/{}.
std::string template_path(const std::string& path) {
  std::string out, seg;
  auto flush = [&] {
    const bool id = !seg.empty() && (std::all_of(seg.begin(), seg.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }) ||
                                     (seg.size() >= 12 && std::all_of(seg.begin(), seg.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); })));
    out += id ? "{}" : seg;
    seg.clear();
  };
  for (char c : path.substr(0, path.find('?'))) {
    if (c == '/') {
      flush();
      out += '/';
    } else {
      seg += c;
    }
  }
  flush();
  return out;
}

// Scalar values worth matching as a key: ids and codes, not statuses, flags or prose.
void key_values(const json& v, const std::string& prefix, std::vector<std::pair<std::string, std::string>>& out, int depth = 0) {
  if (depth > 4) return;
  if (v.is_object()) {
    for (const auto& [k, x] : v.items()) key_values(x, prefix.empty() ? k : prefix + "." + k, out, depth + 1);
    return;
  }
  if (v.is_array()) return;  // line items and lists: not one record's key
  std::string s;
  if (v.is_string()) s = v.get<std::string>();
  else if (v.is_number_integer() && v.get<long long>() >= 1000) s = v.dump();  // small numbers are counts
  if (s.size() < 3 || s.size() > 64) return;
  if (std::none_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) return;
  if (std::any_of(s.begin(), s.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); })) return;
  if (s.find('@') != std::string::npos) return;  // an email is a person, not a work item (optum link's job)
  if (s.size() >= 10 && s[4] == '-' && s[7] == '-') return;  // a date
  if (prefix == "status" || prefix.ends_with(".status")) return;
  out.emplace_back(prefix, s);
}

struct Rec {
  std::string system, resource, id;
  double first = 0, last = 0;
  std::vector<std::pair<std::string, std::string>> keys;  // field -> value, from its writes
  std::map<std::string, std::string> fields;              // every scalar field's last written value
  std::set<std::string> actors;                           // the clients that wrote it
};

void scalars(const json& v, const std::string& prefix, std::map<std::string, std::string>& out, int depth = 0) {
  if (depth > 4) return;
  if (v.is_object()) {
    for (const auto& [k, x] : v.items()) scalars(x, prefix.empty() ? k : prefix + "." + k, out, depth + 1);
    return;
  }
  if (v.is_string()) out[prefix] = v.get<std::string>();
  else if (v.is_number() || v.is_boolean()) out[prefix] = v.dump();
}

std::map<std::string, Rec> records_of(const std::map<std::string, std::vector<json>>& by_tool) {
  std::map<std::string, Rec> recs;  // "system|resource|id"
  for (const auto& [tool, list] : by_tool) {
    for (const auto& r : list) {
      const std::string method = r.value("method", "");
      if (method == "GET" || method == "HEAD" || method == "OPTIONS" || method.empty()) continue;
      const std::string path = template_path(r.value("path", ""));
      const json body = r.contains("request") && r["request"].is_object() && r["request"].contains("body") ? r["request"]["body"] : json();
      const json resp = r.contains("response") && r["response"].is_object() && r["response"].contains("body") ? r["response"]["body"] : json();
      std::string resource, id;
      const json* fields = &body;
      const json params = body.is_object() && body.contains("params") ? body["params"] : json();
      if (params.is_object() && params.value("service", "") == "object" && params.contains("args") && params["args"].is_array() &&
          params["args"].size() >= 5) {  // Odoo's JSON-RPC
        const json& args = params["args"];
        resource = args[3].is_string() ? args[3].get<std::string>() : "";
        const std::string m = args[4].is_string() ? args[4].get<std::string>() : "";
        const json rest = args.size() > 5 ? args[5] : json::array();
        if (m == "create") {
          id = id_text(resp.is_object() && resp.contains("result") ? resp["result"] : json());
          if (rest.is_array() && !rest.empty()) fields = &args[5][0];
        } else if (m == "write" && rest.is_array() && rest.size() >= 2) {
          const json& ids = rest[0];
          id = id_text(ids.is_array() && !ids.empty() ? ids[0] : ids);
          fields = &args[5][1];
        } else {
          continue;
        }
      } else {
        const bool has_id = path.ends_with("/{}");
        const std::string res_path = has_id ? path.substr(0, path.size() - 3) : path;
        resource = res_path.substr(res_path.find_last_of('/') + 1);
        if (has_id) {
          const std::string raw = r.value("path", "");
          const std::string p = raw.substr(0, raw.find('?'));
          id = p.substr(p.find_last_of('/') + 1);
        } else if (resp.is_object() && resp.contains("id")) {
          id = id_text(resp["id"]);
        }
      }
      if (resource.empty() || id.empty()) continue;
      const auto at = parse_iso_time(r.value("started", ""));
      if (!at) continue;
      Rec& rec = recs[tool + "|" + resource + "|" + id];
      if (rec.id.empty()) {
        rec = {tool, resource, id, *at, *at, {}};
      }
      rec.first = std::min(rec.first, *at);
      rec.last = std::max(rec.last, *at);
      key_values(*fields, "", rec.keys);
      scalars(*fields, "", rec.fields);
      if (r.contains("client") && r["client"].is_string()) rec.actors.insert(r["client"].get<std::string>());
      if (resp.is_object() && !resp.contains("result")) key_values(resp, "", rec.keys);  // ids a create answers with
    }
  }
  return recs;
}

double median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  return v.size() % 2 ? v[v.size() / 2] : (v[v.size() / 2 - 1] + v[v.size() / 2]) / 2.0;
}

std::string human(double s) {
  std::ostringstream o;
  if (s < 3600) o << std::lround(s / 60.0) << " min";
  else if (s < 2 * 86400) o << std::round(s / 360.0) / 10.0 << " h";
  else o << std::round(s / 8640.0) / 10.0 << " days";
  return o.str();
}

struct Pairing {
  std::vector<double> gaps;
  long long later_records = 0, earlier_records = 0;
};

// Pairs (earlier record, later record) across two resources, joined by from_field == to_field,
// one to one, the later created after the earlier's last write.
Pairing pair_up(const std::map<std::string, Rec>& recs, const std::string& a_key, const std::string& b_key, const std::string& fa,
                const std::string& fb) {
  std::map<std::string, std::vector<const Rec*>> a_by, b_by;
  Pairing p;
  for (const auto& [k, r] : recs) {
    const std::string rk = r.system + "|" + r.resource;
    if (rk != a_key && rk != b_key) continue;
    (rk == a_key ? p.earlier_records : p.later_records)++;
    std::set<std::string> seen;
    for (const auto& [f, v] : r.keys)
      if (f == (rk == a_key ? fa : fb) && seen.insert(v).second) (rk == a_key ? a_by : b_by)[v].push_back(&r);
  }
  for (const auto& [v, as] : a_by) {
    const auto it = b_by.find(v);
    if (as.size() != 1 || it == b_by.end() || it->second.size() != 1) continue;
    const double gap = it->second[0]->first - as[0]->last;
    if (gap > 0) p.gaps.push_back(gap);
  }
  return p;
}

ojson describe(const Pairing& p, const std::string& a_key, const std::string& b_key, const std::string& fa, const std::string& fb) {
  ojson d = {{"from", {{"system", a_key.substr(0, a_key.find('|'))}, {"resource", a_key.substr(a_key.find('|') + 1)}, {"field", fa}}},
             {"to", {{"system", b_key.substr(0, b_key.find('|'))}, {"resource", b_key.substr(b_key.find('|') + 1)}, {"field", fb}}},
             {"pairs", static_cast<long long>(p.gaps.size())},
             {"later_records", p.later_records},
             {"share_of_later_joined", p.later_records ? std::round(1000.0 * p.gaps.size() / p.later_records) / 10.0 : 0.0}};
  if (!p.gaps.empty()) {
    const auto [lo, hi] = std::minmax_element(p.gaps.begin(), p.gaps.end());
    d["gap"] = {{"median_seconds", std::round(median(p.gaps))}, {"min_seconds", std::round(*lo)}, {"max_seconds", std::round(*hi)},
                {"median", human(median(p.gaps))}};
  }
  return d;
}

// The workflow edits (from the pre-process markers or the MCP tools), each checked against the
// recordings: what it would change, in how many cases, and whether the evidence fits the op.
ojson declared_edits(const std::map<std::string, Rec>& recs, const json& answers, double min_gap_seconds, std::set<std::string>& declared_keys) {
  ojson declared = ojson::array();
  {
    for (const auto& o : answers.value("workflow_edits", json::array())) {
      const std::string op = str(o, "op");
      ojson out = {{"id", str(o, "id")}, {"op", op}, {"name", str(o, "name")}, {"source", str(o, "source")},
                   {"confirmed", str(o, "status") == "confirmed"}};
      if (!str(o, "marked_by").empty()) out["marked_by"] = str(o, "marked_by");
      std::string evidence, warning;
      if (op == "bridge" || op == "join") {
        const std::string a = str(o["from"], "system") + "|" + str(o["from"], "resource");
        const std::string b = str(o["to"], "system") + "|" + str(o["to"], "resource");
        declared_keys.insert(a + ">" + b);
        const Pairing p = pair_up(recs, a, b, str(o["key"], "from"), str(o["key"], "to"));
        if (!str(o, "typical").empty()) out["typical"] = str(o, "typical");
        const ojson d = describe(p, a, b, str(o["key"], "from"), str(o["key"], "to"));  // kept: items() is a view of it
        for (const auto& [k, v] : d.items()) out[k] = v;
        evidence = p.gaps.empty() ? "not seen in this window: no records joined by the key"
                                  : std::to_string(p.gaps.size()) + " cases joined by the key";
        if (!p.gaps.empty()) {
          const double m = median(p.gaps);
          if (op == "bridge" && m < min_gap_seconds) warning = "the gap is under a minute: software joins these, so it's a join, not a bridge";
          if (op == "join" && m > 3600) warning = "the gap is over an hour: something happens off the software between, so it's a bridge";
        }
      } else if (op == "divide") {
        const std::string wk = str(o["workflow"], "system") + "|" + str(o["workflow"], "resource");
        const std::string field = str(o["by"], "field");
        std::map<std::string, std::string> part_of;
        for (const auto& p : o["parts"])
          for (const auto& v : p["values"]) part_of[v.is_string() ? v.get<std::string>() : v.dump()] = str(p, "name");
        std::map<std::string, long long> counts;
        long long none = 0, records = 0;
        for (const auto& [k, r] : recs) {
          if (r.system + "|" + r.resource != wk) continue;
          ++records;
          std::set<std::string> parts;
          if (!field.empty()) {
            const auto it = r.fields.find(field);
            if (it != r.fields.end() && part_of.count(it->second)) parts.insert(part_of[it->second]);
          } else {
            for (const auto& a : r.actors)
              if (part_of.count(a)) parts.insert(part_of[a]);
          }
          if (parts.size() == 1) ++counts[*parts.begin()];
          else ++none;  // no part, or (by actor) more than one
        }
        ojson split = ojson::object();
        for (const auto& [n, c] : counts) split[n] = c;
        out["workflow"] = o["workflow"];
        out["by"] = o["by"];
        out["records"] = records;
        out["parts"] = split;
        out["in_no_part"] = none;
        evidence = records ? std::to_string(records - none) + " of " + std::to_string(records) + " records fall in a part" : "no records of it in this window";
        if (counts.size() < 2 && records) warning = "only one part has records: nothing to divide in this window";
      } else if (op == "merge") {
        ojson per = ojson::array();
        long long empty = 0;
        for (const auto& w : o["workflows"]) {
          long long n = 0;
          for (const auto& [k, r] : recs)
            if (r.system == str(w, "system") && r.resource == str(w, "resource")) ++n;
          per.push_back({{"system", str(w, "system")}, {"resource", str(w, "resource")}, {"records", n}});
          if (!n) ++empty;
        }
        out["workflows"] = per;
        evidence = std::to_string(per.size() - empty) + " of " + std::to_string(per.size()) + " workflows have records in this window";
        if (empty) warning = "a workflow to merge has no records here: check its system and resource";
      }
      out["evidence"] = evidence;
      if (!warning.empty()) out["warning"] = warning;
      out["status"] = std::string(out["confirmed"].get<bool>() ? "confirmed" : "proposed") + ": " + evidence;
      declared.push_back(out);
    }
  }
  return declared;
}

}  // namespace

std::vector<std::string> check_answers(const json& a) {
  std::vector<std::string> problems, warnings;
  if (!a.is_object()) throw IrError("answers: not a JSON object");
  std::set<std::string> ids, interviews;
  auto take_id = [&](const json& x, const std::string& where) {
    const std::string id = str(x, "id");
    if (id.empty()) problems.push_back(where + ": no \"id\"");
    else if (!ids.insert(id).second) problems.push_back(where + ": id \"" + id + "\" is used twice");
    return id;
  };
  for (const auto& iv : a.value("interviews", json::array())) {
    const std::string id = take_id(iv, "interview");
    interviews.insert(id);
    const std::string who = str(iv, "who");
    if (who.empty()) problems.push_back("interview " + id + ": no \"who\" (a role: \"team lead\", \"QC inspector\")");
    if (who.find('@') != std::string::npos) warnings.push_back("interview " + id + ": \"who\" looks like an email; a role is enough");
    if (!iv.contains("answers") || !iv["answers"].is_array() || iv["answers"].empty()) problems.push_back("interview " + id + ": no answers");
    for (const auto& qa : iv.value("answers", json::array()))
      if (str(qa, "q").empty() || str(qa, "a").empty()) problems.push_back("interview " + id + ": an answer needs \"q\" and \"a\"");
  }
  auto check_source = [&](const json& x, const std::string& where) {
    const std::string s = str(x, "source");
    if (s.empty()) problems.push_back(where + ": no \"source\" (an interview's id, or \"document: ...\")");
    else if (s.rfind("document:", 0) != 0 && !interviews.count(s)) problems.push_back(where + ": source \"" + s + "\" isn't an interview");
  };
  for (const auto& f : a.value("facts", json::array())) {
    const std::string id = take_id(f, "fact");
    if (str(f, "fact").empty()) problems.push_back("fact " + id + ": no \"fact\"");
    check_source(f, "fact " + id);
  }
  auto workflow_ok = [](const json& w) { return !str(w, "system").empty() && !str(w, "resource").empty(); };
  for (const auto& o : a.value("workflow_edits", json::array())) {
    const std::string op = str(o, "op");
    const std::string id = take_id(o, "workflow edit");
    const std::string where = op + " " + id;
    const std::string status = o.contains("status") ? str(o, "status") : "proposed";
    if (status != "proposed" && status != "confirmed") problems.push_back(where + ": status is proposed or confirmed");
    if (op == "bridge" || op == "join") {
      for (const char* side : {"from", "to"})
        if (!workflow_ok(o.value(side, json::object()))) problems.push_back(where + ": \"" + side + "\" needs a system and a resource");
      const json key = o.value("key", json::object());
      if (str(key, "from").empty() || str(key, "to").empty())
        problems.push_back(where + ": \"key\" needs the field on each side ({\"from\": ..., \"to\": ...})");
    } else if (op == "divide") {
      if (!workflow_ok(o.value("workflow", json::object()))) problems.push_back(where + ": \"workflow\" needs a system and a resource");
      const json by = o.value("by", json::object());
      if (str(by, "field").empty() && !by.value("actor", false)) problems.push_back(where + ": \"by\" is {\"field\": F} or {\"actor\": true}");
      const json parts = o.value("parts", json::array());
      if (!parts.is_array() || parts.size() < 2) problems.push_back(where + ": \"parts\" needs two or more");
      std::set<std::string> seen;
      for (const auto& p : parts) {
        if (str(p, "name").empty() || !p.contains("values") || !p["values"].is_array() || p["values"].empty())
          problems.push_back(where + ": each part needs a \"name\" and its \"values\"");
        for (const auto& v : p.value("values", json::array()))
          if (v.is_string() && !seen.insert(v.get<std::string>()).second)
            problems.push_back(where + ": the value \"" + v.get<std::string>() + "\" is in two parts");
      }
    } else if (op == "merge") {
      const json ws = o.value("workflows", json::array());
      if (!ws.is_array() || ws.size() < 2) problems.push_back(where + ": \"workflows\" needs two or more");
      for (const auto& w : ws)
        if (!workflow_ok(w)) problems.push_back(where + ": each workflow needs a system and a resource");
      if (str(o, "name").empty()) problems.push_back(where + ": a merge needs the process's \"name\"");
    } else {
      problems.push_back("workflow edit " + id + ": op is bridge, join, divide or merge, got \"" + op + "\"");
    }
    check_source(o, where);
  }
  if (!problems.empty()) {
    std::string msg = "answers: " + std::to_string(problems.size()) + " problem(s):";
    for (const auto& p : problems) msg += "\n  " + p;
    throw IrError(msg);
  }
  return warnings;
}

ojson find_bridges(const BridgeOptions& opt) {
  if (opt.answers) check_answers(*opt.answers);
  InferOptions io;
  io.recordings = opt.recordings;
  const auto recs = records_of(load_recordings(io));

  // Candidates: for each pair of resources in different systems, the field pairs whose values join
  // records one to one, the later created after the earlier.
  std::map<std::string, std::set<std::string>> fields_of;  // "system|resource" -> fields with key values
  for (const auto& [k, r] : recs)
    for (const auto& [f, v] : r.keys) fields_of[r.system + "|" + r.resource].insert(f);
  std::map<std::pair<std::string, std::string>, std::vector<ojson>> found;  // (a, b) -> field pairs
  // Index values: resource -> value -> fields holding it, to look up only the pairs that share a value.
  std::map<std::string, std::map<std::string, std::set<std::string>>> values;
  for (const auto& [k, r] : recs)
    for (const auto& [f, v] : r.keys) values[r.system + "|" + r.resource][v].insert(f);
  std::set<std::tuple<std::string, std::string, std::string, std::string>> tried;
  for (const auto& [a, av] : values)
    for (const auto& [b, bv] : values) {
      if (a.substr(0, a.find('|')) == b.substr(0, b.find('|'))) continue;  // the same system: not an offline step
      for (const auto& [v, afs] : av) {
        const auto it = bv.find(v);
        if (it == bv.end()) continue;
        for (const auto& fa : afs)
          for (const auto& fb : it->second) {
            if (!tried.insert({a, b, fa, fb}).second) continue;
            const Pairing p = pair_up(recs, a, b, fa, fb);
            if (static_cast<long long>(p.gaps.size()) < opt.min_pairs) continue;
            if (median(p.gaps) < opt.min_gap_seconds) continue;  // software joins them already
            found[{a, b}].push_back(describe(p, a, b, fa, fb));
          }
      }
    }
  // Per pair of resources, the field pair joining the most records.
  ojson candidates = ojson::array();
  for (auto& [ab, list] : found) {
    std::stable_sort(list.begin(), list.end(), [](const ojson& x, const ojson& y) { return x["pairs"].get<long long>() > y["pairs"].get<long long>(); });
    ojson c = list.front();
    c["status"] = "proposed: one process with a step off the software between; a person confirms it in the answers file";
    candidates.push_back(c);
  }

  std::set<std::string> declared_keys;
  const ojson declared = opt.answers ? declared_edits(recs, *opt.answers, opt.min_gap_seconds, declared_keys) : ojson::array();
  for (auto& c : candidates)
    if (declared_keys.count(c["from"]["system"].get<std::string>() + "|" + c["from"]["resource"].get<std::string>() + ">" +
                            c["to"]["system"].get<std::string>() + "|" + c["to"]["resource"].get<std::string>()))
      c["status"] = "in the answers file (see edits)";
  return {{"bridges_version", "0.1"},
          {"rules", "a candidate joins records of one resource to records created later in another system, one to one, by a field "
                    "with the same value in both (an id or a code: not a status, a date, an email or a small number); at least " +
                        std::to_string(opt.min_pairs) + " pairs, with a median gap over " + std::to_string(std::lround(opt.min_gap_seconds)) +
                        " s (closer, and software joins them already). A candidate is a proposal: a person confirms it by declaring it "
                        "in the answers file, with its source"},
          {"candidates", candidates},
          {"edits", declared}};
}

std::string bridges_markdown(const ojson& r) {
  std::ostringstream md;
  md << "# Offline steps: where a process leaves the software\n\n" << r["rules"].get<std::string>() << ".\n";
  auto line = [&](const ojson& b) {
    md << "- **" << b["from"]["system"].get<std::string>() << " " << b["from"]["resource"].get<std::string>() << "** (`"
       << b["from"]["field"].get<std::string>() << "`) → **" << b["to"]["system"].get<std::string>() << " "
       << b["to"]["resource"].get<std::string>() << "** (`" << b["to"]["field"].get<std::string>() << "`): " << b["pairs"] << " cases, "
       << b["share_of_later_joined"] << "% of the later records";
    if (b.contains("gap"))
      md << (b.value("op", "") == "join" ? "; the later record follows after " : "; the step off the software takes ")
         << b["gap"]["median"].get<std::string>() << " (median)";
    md << ". *" << b["status"].get<std::string>() << "*\n";
  };
  md << "\n## Workflow edits (the answers file)\n\n";
  if (r["edits"].empty()) md << "None.\n";
  for (const auto& d : r["edits"]) {
    md << "**" << d["op"].get<std::string>() << " " << d["id"].get<std::string>()
       << (d["name"].get<std::string>().empty() ? "" : ": " + d["name"].get<std::string>()) << "** (from " << d["source"].get<std::string>()
       << (d.contains("marked_by") ? ", marked by " + d["marked_by"].get<std::string>() : "") << ")\n";
    if (d.contains("from")) line(d);
    else md << "- *" << d["status"].get<std::string>() << "*\n";
    if (d.contains("warning")) md << "- **Check:** " << d["warning"].get<std::string>() << "\n";
    md << "\n";
  }
  md << "\n## Found in the recordings\n\n";
  if (r["candidates"].empty()) md << "None.\n";
  for (const auto& c : r["candidates"]) line(c);
  return md.str();
}

ojson workflow_edit_evidence(const std::map<std::string, std::vector<json>>& by_tool, const json& answers, double min_gap_seconds) {
  std::set<std::string> keys;
  return declared_edits(records_of(by_tool), answers, min_gap_seconds, keys);
}

std::map<std::string, std::map<std::string, std::vector<json>>> divide_recordings(const std::map<std::string, std::vector<json>>& by_tool,
                                                                                  const json& edit) {
  const std::string system = str(edit["workflow"], "system"), resource = str(edit["workflow"], "resource");
  const std::string field = str(edit["by"], "field");
  std::map<std::string, std::string> part_of_value;
  for (const auto& p : edit["parts"])
    for (const auto& v : p["values"]) part_of_value[v.is_string() ? v.get<std::string>() : v.dump()] = str(p, "name");
  // Each case record's part: by its field's last written value, or by the one client that wrote it.
  std::map<std::string, std::string> part_of;  // id -> part ("" if none, or more than one)
  for (const auto& [k, r] : records_of(by_tool)) {
    if (r.system != system || r.resource != resource) continue;
    std::set<std::string> parts;
    if (!field.empty()) {
      const auto it = r.fields.find(field);
      if (it != r.fields.end() && part_of_value.count(it->second)) parts.insert(part_of_value[it->second]);
    } else {
      for (const auto& a : r.actors)
        if (part_of_value.count(a)) parts.insert(part_of_value[a]);
    }
    part_of[r.id] = parts.size() == 1 ? *parts.begin() : "";
  }
  // The ids a recording is about, when it is about the case resource.
  auto ids_of = [&](const json& r) {
    std::set<std::string> ids;
    const json body = r.contains("request") && r["request"].is_object() && r["request"].contains("body") ? r["request"]["body"] : json();
    const json resp = r.contains("response") && r["response"].is_object() && r["response"].contains("body") ? r["response"]["body"] : json();
    const json params = body.is_object() && body.contains("params") ? body["params"] : json();
    if (params.is_object() && params.contains("args") && params["args"].is_array() && params["args"].size() >= 5) {
      const json& args = params["args"];
      if (!args[3].is_string() || args[3].get<std::string>() != resource) return ids;
      if (args[4] == "create") ids.insert(id_text(resp.is_object() && resp.contains("result") ? resp["result"] : json()));
      else if (args.size() > 5 && args[5].is_array() && !args[5].empty()) {
        const json& first = args[5][0];
        if (first.is_array())
          for (const auto& x : first) ids.insert(id_text(x));
        else
          ids.insert(id_text(first));
      }
      return ids;
    }
    const std::string raw = r.value("path", "");
    const std::string path = template_path(raw);
    const bool has_id = path.ends_with("/{}");
    const std::string res_path = has_id ? path.substr(0, path.size() - 3) : path;
    if (res_path.substr(res_path.find_last_of('/') + 1) != resource) return ids;
    if (has_id) {
      const std::string p = raw.substr(0, raw.find('?'));
      ids.insert(p.substr(p.find_last_of('/') + 1));
    } else if (resp.is_object() && resp.contains("id")) {
      ids.insert(id_text(resp["id"]));
    }
    return ids;
  };
  std::map<std::string, std::map<std::string, std::vector<json>>> out;
  for (const auto& p : edit["parts"]) {
    const std::string part = str(p, "name");
    auto& kept = out[part];
    for (const auto& [tool, recs] : by_tool) {
      auto& list = kept[tool];
      for (const auto& r : recs) {
        if (tool == system) {
          bool other = false;
          for (const auto& id : ids_of(r)) {
            const auto it = part_of.find(id);
            if (it != part_of.end() && it->second != part) other = true;
          }
          if (other) continue;  // another part's case (or one in no part)
        }
        list.push_back(r);
      }
    }
  }
  return out;
}

}  // namespace optum
