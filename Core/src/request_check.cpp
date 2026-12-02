// optum check-requests: the requests a company sends, against a vendor's new version (request_check.hpp).
#include "optum/request_check.hpp"

#include <set>
#include <sstream>

#include "optum/ir.hpp"

namespace optum {
namespace {

using nlohmann::json;
using ojson = nlohmann::ordered_json;

std::string head(const std::string& f) {
  const auto cut = f.find_first_of(".[");
  return cut == std::string::npos ? f : f.substr(0, cut);
}

// A local $ref (#/components/...), followed; anything else is returned as is.
const json& deref(const json& doc, const json& v, int depth = 0) {
  if (depth > 16 || !v.is_object() || !v.contains("$ref") || !v["$ref"].is_string()) return v;
  const std::string ref = v["$ref"].get<std::string>();
  if (ref.rfind("#/", 0) != 0) return v;
  const json* at = &doc;
  std::stringstream ss(ref.substr(2));
  for (std::string part; std::getline(ss, part, '/');) {
    for (std::size_t p; (p = part.find("~1")) != std::string::npos;) part.replace(p, 2, "/");
    for (std::size_t p; (p = part.find("~0")) != std::string::npos;) part.replace(p, 2, "~");
    if (!at->is_object() || !at->contains(part)) return v;
    at = &(*at)[part];
  }
  return deref(doc, *at, depth + 1);
}

std::vector<std::string> segments(const std::string& p) {
  std::vector<std::string> out;
  std::stringstream ss(p.substr(0, p.find('?')));
  for (std::string seg; std::getline(ss, seg, '/');)
    if (!seg.empty()) out.push_back(seg);
  return out;
}

// A path with its parameters blanked: /v1/payment_intents/{intent} -> /v1/payment_intents/{}.
std::string blank(const std::string& p) {
  std::string out;
  for (std::size_t i = 0; i < p.size(); ++i) {
    if (p[i] == '{') {
      const auto close = p.find('}', i);
      if (close != std::string::npos) {
        out += "{}";
        i = close;
        continue;
      }
    }
    out += p[i];
  }
  return out;
}

struct Accepts {
  bool any_body = false;      // the body takes fields not listed (additionalProperties true or a schema)
  bool open_default = false;  // a schema lists properties and says nothing of others: OpenAPI takes them
  std::set<std::string> body, query, required_body, required_query;
};

// The properties of an object schema, through allOf/anyOf/oneOf; any = it says it takes fields not
// listed; open = a schema with properties and no additionalProperties (open by JSON Schema's default,
// though vendors often mean it closed). Required: only an object's own and allOf's (anyOf/oneOf
// alternatives don't all apply).
void properties(const json& doc, const json& s0, std::set<std::string>& props, std::set<std::string>* required, bool& any, bool& open,
                int depth = 0) {
  const json& s = deref(doc, s0);
  if (depth > 8 || !s.is_object()) {
    any = true;
    return;
  }
  bool composed = false;
  for (const char* k : {"allOf", "anyOf", "oneOf"})
    if (s.contains(k) && s[k].is_array()) {
      composed = true;
      for (const auto& x : s[k]) properties(doc, x, props, std::string(k) == "allOf" ? required : nullptr, any, open, depth + 1);
    }
  if (s.contains("properties") && s["properties"].is_object()) {
    for (const auto& [k, v] : s["properties"].items()) props.insert(k);
    if (!s.contains("additionalProperties")) open = true;
  } else if (!composed)
    any = true;
  if (s.contains("additionalProperties") && !(s["additionalProperties"].is_boolean() && !s["additionalProperties"].get<bool>())) any = true;
  if (required && s.contains("required") && s["required"].is_array())
    for (const auto& r : s["required"])
      if (r.is_string()) required->insert(r.get<std::string>());
}

Accepts accepts(const json& doc, const json& path_item, const json& op) {
  Accepts a;
  auto param = [&](const json& p0) {
    const json& p = deref(doc, p0);
    if (!p.is_object() || !p.contains("name") || !p["name"].is_string()) return;
    const std::string where = p.value("in", ""), name = p["name"].get<std::string>();
    if (where != "query") return;
    a.query.insert(head(name));
    if (p.value("required", false)) a.required_query.insert(head(name));
  };
  for (const json* list : {&path_item, &op})
    if (list->contains("parameters") && (*list)["parameters"].is_array())
      for (const auto& p : (*list)["parameters"]) param(p);
  const json& body = op.contains("requestBody") ? deref(doc, op["requestBody"]) : json();
  if (body.is_object() && body.contains("content") && body["content"].is_object()) {
    for (const auto& [type, media] : body["content"].items())
      if (media.is_object() && media.contains("schema"))
        properties(doc, media["schema"], a.body, &a.required_body, a.any_body, a.open_default);
  }
  return a;
}

}  // namespace

ojson check_requests(const RequestCheckInputs& in) {
  if (!in.openapi.is_object() || !in.openapi.contains("paths") || !in.openapi["paths"].is_object())
    throw IrError("check-requests: the description isn't OpenAPI (no \"paths\")");
  if (!in.spec.is_object() || !in.spec.contains("operations")) throw IrError("check-requests: the spec has no \"operations\" (optum infer's <tool>.spec.json)");
  static const std::set<std::string> methods = {"get", "put", "post", "delete", "patch", "head", "options"};
  struct Offered {
    std::string method, path;
    const json* item;
    const json* op;
  };
  std::vector<Offered> offered;
  for (const auto& [path, item] : in.openapi["paths"].items())
    if (item.is_object())
      for (const auto& [m, op] : item.items())
        if (methods.count(m) && op.is_object()) {
          std::string up = m;
          for (auto& c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
          offered.push_back({up, blank(path), &item, &op});
        }
  ojson ops = ojson::array();
  bool passed = true;
  for (const auto& [key, op] : in.spec["operations"].items()) {
    const auto sp = key.find(' ');
    if (sp == std::string::npos || key.rfind("rpc ", 0) == 0) continue;  // RPC and GraphQL: not paths
    const std::string method = key.substr(0, sp), path = key.substr(sp + 1);
    if (path.find(' ') != std::string::npos) continue;  // "POST /graphql mutation x": not a REST operation
    // The offered operation: the same segments, a parameter ({}) matching any one, or the recorded
    // path ending with it (a base path before); the most literal segments win (/customers/search
    // over /customers/{}).
    const Offered* match = nullptr;
    int best = -1;
    const auto rec_segs = segments(path);
    for (const auto& o : offered) {
      if (o.method != method) continue;
      const auto segs = segments(o.path);
      if (segs.size() > rec_segs.size() || (segs.empty() && !rec_segs.empty())) continue;
      const std::size_t off = rec_segs.size() - segs.size();
      int literal = 0;
      bool ok = true;
      for (std::size_t i = 0; i < segs.size() && ok; ++i) {
        if (segs[i] == "{}") continue;
        if (segs[i] == rec_segs[off + i]) ++literal;
        else ok = false;
      }
      if (ok && off > 0 && rec_segs[off - 1] == "{}") ok = false;  // an id before the offered path: not a base path
      if (ok && literal > best) match = &o, best = literal;
    }
    ojson r = {{"operation", key}, {"calls", op.value("calls", 0LL)}};
    if (!match) {
      r["status"] = "gone";
      r["why"] = "the version has no such operation";
      passed = false;
      ops.push_back(r);
      continue;
    }
    r["matched"] = match->method + " " + match->path;
    const Accepts a = accepts(in.openapi, *match->item, *match->op);
    std::set<std::string> sent_body, sent_query;
    if (op.contains("request_fields") && op["request_fields"].is_object())
      for (const auto& [f, t] : op["request_fields"].items()) sent_body.insert(head(f));
    if (op.contains("query") && op["query"].is_array())
      for (const auto& q : op["query"])
        if (q.is_string()) sent_query.insert(head(q.get<std::string>()));
    ojson not_accepted = ojson::array(), newly_required = ojson::array(), not_listed = ojson::array();
    if (!a.any_body)
      for (const auto& f : sent_body)
        if (!a.body.count(f) && !a.query.count(f)) (a.open_default ? not_listed : not_accepted).push_back(f);
    // Every query key is judged, the operation listing none included: a query the version no longer
    // lists is a query it no longer takes.
    for (const auto& q : sent_query)
      if (!a.query.count(q) && !a.body.count(q)) not_accepted.push_back(q + " (query)");
    for (const auto& f : a.required_body)
      if (!sent_body.count(f) && !sent_query.count(f)) newly_required.push_back(f);
    for (const auto& q : a.required_query)
      if (!sent_query.count(q)) newly_required.push_back(q + " (query)");
    r["not_accepted"] = not_accepted;
    r["newly_required"] = newly_required;
    if (!not_listed.empty()) r["not_listed"] = not_listed;
    if (!not_accepted.empty() || !newly_required.empty()) {
      r["status"] = "changed";
      passed = false;
    } else if (!not_listed.empty()) {
      r["status"] = "ok (fields not listed, the schema doesn't close: check)";
    } else {
      r["status"] = a.any_body && !sent_body.empty() ? "ok (body takes any field: not judged)" : "ok";
    }
    ops.push_back(r);
  }
  ojson out = ojson::object();
  out["tool"] = in.tool;
  const json info = in.openapi.value("info", json::object());
  out["version"] = info.is_object() ? info.value("version", "") : "";
  out["operations"] = ops;
  out["passed"] = passed;
  out["not_checked"] = {"values the version rejects though the field is still taken (a removed enum value, a new format)",
                        "RPC and GraphQL operations", "behaviour: replay recorded requests in the vendor's test mode for that"};
  return out;
}

std::string check_requests_markdown(const ojson& r) {
  std::ostringstream s;
  s << "# Requests against " << r["tool"].get<std::string>() << " " << r["version"].get<std::string>() << "\n\n"
    << (r["passed"].get<bool>() ? "**passed**: every request the company sends is still taken." : "**failed**: requests the version won't take.") << "\n\n";
  s << "| Operation | Calls | Status | Not accepted | Newly required |\n|---|---|---|---|---|\n";
  auto list = [](const ojson& a) {
    std::string out;
    for (const auto& x : a) out += (out.empty() ? "" : ", ") + ("`" + x.get<std::string>() + "`");
    return out;
  };
  for (const auto& o : r["operations"])
    s << "| " << o["operation"].get<std::string>() << " | " << o["calls"].dump() << " | " << o["status"].get<std::string>() << " | "
      << (o.contains("not_accepted") ? list(o["not_accepted"]) : "")
      << (o.contains("not_listed") ? (o["not_accepted"].empty() ? "" : ", ") + list(o["not_listed"]) + " (not listed)" : "") << " | " << (o.contains("newly_required") ? list(o["newly_required"]) : "") << " |\n";
  s << "\nNot checked: ";
  bool first = true;
  for (const auto& n : r["not_checked"]) s << (first ? "" : "; ") << n.get<std::string>(), first = false;
  s << ".\n";
  return s.str();
}

}  // namespace optum
