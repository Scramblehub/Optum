#include "optum/infer.hpp"

#include <algorithm>
#include <regex>
#include <unordered_set>
#include <cstring>
#include <array>
#include <cctype>
#include <fstream>
#include <iostream>
#include <map>
#include <unordered_map>
#include <set>
#include <optional>
#include <tuple>

#include "optum/ir.hpp"

namespace optum {
namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;
using FieldMap = std::map<std::string, std::set<std::string>>;  // field path -> kinds seen

bool is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }
bool is_alnum(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }

// An id-like path segment: digits, a uuid, a long hex id, or a Stripe-style prefix_id.
bool id_segment(std::string_view s) {
  if (s.empty()) return false;
  if (std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) return true;
  if (s.size() >= 36 && s[8] == '-' && std::all_of(s.begin(), s.begin() + 8, is_hex) &&
      std::all_of(s.begin() + 9, s.end(), [](char c) { return is_hex(c) || c == '-'; })) {
    return true;
  }
  if (s.size() >= 24 && std::all_of(s.begin(), s.end(), is_hex)) return true;
  const auto us = s.find('_');
  if (us >= 2 && us <= 4 && us != std::string_view::npos && s.size() - us - 1 >= 8 &&
      std::all_of(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(us), [](char c) { return c >= 'a' && c <= 'z'; }) &&
      std::all_of(s.begin() + static_cast<std::ptrdiff_t>(us) + 1, s.end(), is_alnum)) {
    return true;
  }
  // A generated token (a spreadsheet's document id, an Airtable-style table id): 12 or more letters
  // and digits, with the digits in two or more separate runs. Names a person gives ("orders2024",
  // "VIPs", "v3") have none or one run, so they stay.
  if (s.size() >= 12 && std::all_of(s.begin(), s.end(), is_alnum)) {
    int runs = 0, letters = 0;
    bool in_digits = false;
    for (char c : s) {
      const bool d = c >= '0' && c <= '9';
      if (d && !in_digits) ++runs;
      if (!d) ++letters;
      in_digits = d;
    }
    if (runs >= 2 && letters >= 2) return true;
  }
  return false;
}

// How a JSON value prints in the spec's text: strings as they are, null as None (the format the
// specs have always used).
std::string text_of(const json& v) {
  if (v.is_string()) return v.get<std::string>();
  if (v.is_null()) return "None";
  if (v.is_boolean()) return v.get<bool>() ? "True" : "False";
  return v.dump();
}

bool truthy(const json& v) {
  if (v.is_null()) return false;
  if (v.is_boolean()) return v.get<bool>();
  if (v.is_number()) return v != 0;
  if (v.is_string() || v.is_array() || v.is_object()) return !v.empty();
  return true;
}

const char* kind_of(const json& v) {
  if (v.is_null()) return "null";
  if (v.is_boolean()) return "bool";
  if (v.is_number()) return "number";
  if (v.is_string()) return "string";
  if (v.is_array()) return "list";
  return "object";
}

// Field paths and the kinds seen: {"billing.email": {"string"}, "line_items[].quantity": {"number"}}.
void fields_of(const json& value, const std::string& prefix, FieldMap& out, int depth = 0) {
  if (depth > 3) return;
  if (value.is_object()) {
    for (const auto& [k, v] : value.items()) {
      const std::string path = prefix + k;
      out[path].insert(kind_of(v));
      if (v.is_object()) fields_of(v, path + ".", out, depth + 1);
      else if (v.is_array() && !v.empty() && v[0].is_object()) fields_of(v[0], path + "[].", out, depth + 1);
    }
  } else if (value.is_array() && !value.empty() && value[0].is_object()) {
    fields_of(value[0], prefix, out, depth + 1);
  }
}

const json& member(const json& obj, const char* key) {
  static const json null_value;
  if (!obj.is_object()) return null_value;
  const auto it = obj.find(key);
  return it == obj.end() ? null_value : *it;
}

// ------------------------------------------------------------------------ SOAP and gRPC
//
// Both hide the operation in the body (the audit's W7 and W8): one URL for every SOAP operation, an
// opaque binary body for gRPC. Each is read into an operation, a resource, and the request's and the
// answer's values, as JSON, so the rest of infer treats them as it treats REST and JSON-RPC.

struct Enveloped {
  std::string op, endpoint, resource;
  json request, response;
};

// An operation's noun: CreateOrder -> Order, ListCustomersResponse -> Customers, GetInvoice -> Invoice.
std::string noun_of(std::string n) {
  for (const char* suf : {"Response", "Request", "Result"})
    if (n.size() > std::strlen(suf) && n.compare(n.size() - std::strlen(suf), std::strlen(suf), suf) == 0) n.resize(n.size() - std::strlen(suf));
  for (const char* verb : {"Create", "Get", "Update", "Delete", "Remove", "List", "Find", "Search", "Cancel", "Add", "Set", "Submit", "Fetch",
                           "Upsert", "Confirm", "Close", "Open", "Approve", "Reject", "Mark", "Send", "Post", "Read", "Start", "Stop", "Complete"}) {
    const std::size_t v = std::strlen(verb);
    if (n.size() > v && n.compare(0, v, verb) == 0 && std::isupper(static_cast<unsigned char>(n[v]))) return n.substr(v);
  }
  return n;
}

// A minimal XML reader, enough for SOAP: elements, text, CDATA; attributes, comments and
// declarations skipped; namespace prefixes dropped. An element with only text is a value (a
// number when it reads as one), with children an object, repeated children a list.
struct XmlNode {
  std::string name, text;
  std::vector<XmlNode> kids;
};

std::optional<XmlNode> xml_parse(const std::string& x, std::size_t& i, int depth = 0) {
  if (depth > 40) return std::nullopt;
  auto skip_misc = [&] {
    while (i < x.size()) {
      while (i < x.size() && std::isspace(static_cast<unsigned char>(x[i]))) ++i;
      if (x.compare(i, 4, "<!--") == 0) {
        const auto e = x.find("-->", i);
        i = e == std::string::npos ? x.size() : e + 3;
      } else if (x.compare(i, 2, "<?") == 0 || x.compare(i, 2, "<!") == 0) {
        const auto e = x.find('>', i);
        i = e == std::string::npos ? x.size() : e + 1;
      } else {
        break;
      }
    }
  };
  skip_misc();
  if (i >= x.size() || x[i] != '<') return std::nullopt;
  XmlNode n;
  std::size_t j = i + 1;
  while (j < x.size() && !std::isspace(static_cast<unsigned char>(x[j])) && x[j] != '>' && x[j] != '/') ++j;
  n.name = x.substr(i + 1, j - i - 1);
  if (const auto c = n.name.find(':'); c != std::string::npos) n.name = n.name.substr(c + 1);
  const auto close = x.find('>', j);
  if (close == std::string::npos) return std::nullopt;
  i = close + 1;
  if (x[close - 1] == '/') return n;  // <empty/>
  while (i < x.size()) {
    if (x.compare(i, 2, "</") == 0) {
      const auto e = x.find('>', i);
      i = e == std::string::npos ? x.size() : e + 1;
      break;
    }
    if (x.compare(i, 9, "<![CDATA[") == 0) {
      const auto e = x.find("]]>", i);
      n.text += x.substr(i + 9, (e == std::string::npos ? x.size() : e) - i - 9);
      i = e == std::string::npos ? x.size() : e + 3;
      continue;
    }
    if (x[i] == '<') {
      if (x.compare(i, 4, "<!--") == 0 || x.compare(i, 2, "<?") == 0) {
        skip_misc();
        continue;
      }
      auto kid = xml_parse(x, i, depth + 1);
      if (!kid) return std::nullopt;
      n.kids.push_back(std::move(*kid));
      continue;
    }
    const auto lt = x.find('<', i);
    n.text += x.substr(i, (lt == std::string::npos ? x.size() : lt) - i);
    i = lt == std::string::npos ? x.size() : lt;
  }
  return n;
}

json xml_value(const XmlNode& n) {
  if (n.kids.empty()) {
    std::string t = n.text;
    t.erase(0, t.find_first_not_of(" \t\r\n"));
    t.erase(t.find_last_not_of(" \t\r\n") + 1);
    char* end = nullptr;
    const double d = std::strtod(t.c_str(), &end);
    if (!t.empty() && end == t.c_str() + t.size()) return d;
    return t;
  }
  json o = json::object();
  for (const auto& k : n.kids) {
    json v = xml_value(k);
    if (!o.contains(k.name)) o[k.name] = std::move(v);
    else {
      if (!o[k.name].is_array()) o[k.name] = json::array({o[k.name]});
      o[k.name].push_back(std::move(v));
    }
  }
  return o;
}

// The first element inside a SOAP envelope's Body.
const XmlNode* soap_operation(const XmlNode& env) {
  if (env.name != "Envelope") return nullptr;
  for (const auto& b : env.kids)
    if (b.name == "Body" && !b.kids.empty()) return &b.kids[0];
  return nullptr;
}

std::string b64_decode(const std::string& in) {
  static const std::string t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  uint32_t v = 0;
  int bits = 0;
  for (char c : in) {
    const auto p = t.find(c);
    if (p == std::string::npos) continue;
    v = v << 6 | static_cast<uint32_t>(p);
    bits += 6;
    if (bits >= 8) bits -= 8, out.push_back(static_cast<char>((v >> bits) & 0xFF));
  }
  return out;
}

// Protobuf's wire format, read without its schema: numbered fields ("#1"), numbers, strings (valid,
// printable UTF-8) and nested messages (when the bytes read as one); nullopt when they don't read.
std::optional<json> protobuf_value(std::string_view b, int depth = 0) {
  if (depth > 12) return std::nullopt;
  json o = json::object();
  std::size_t i = 0;
  auto varint = [&](uint64_t& v) {
    v = 0;
    for (int shift = 0; shift < 64 && i < b.size(); shift += 7) {
      const auto c = static_cast<unsigned char>(b[i++]);
      v |= static_cast<uint64_t>(c & 0x7F) << shift;
      if (!(c & 0x80)) return true;
    }
    return false;
  };
  while (i < b.size()) {
    uint64_t key = 0;
    if (!varint(key) || key >> 3 == 0) return std::nullopt;
    const std::string name = "#" + std::to_string(key >> 3);
    json v;
    switch (key & 7) {
      case 0: {
        uint64_t n = 0;
        if (!varint(n)) return std::nullopt;
        v = n;
        break;
      }
      case 1:
      case 5: {
        const std::size_t w = (key & 7) == 1 ? 8 : 4;
        if (i + w > b.size()) return std::nullopt;
        uint64_t n = 0;
        std::memcpy(&n, b.data() + i, w);
        i += w;
        v = n;
        break;
      }
      case 2: {
        uint64_t len = 0;
        if (!varint(len) || len > b.size() - i) return std::nullopt;
        const std::string_view sub = b.substr(i, len);
        i += len;
        const bool text = !sub.empty() && std::all_of(sub.begin(), sub.end(), [](char c) {
          const auto u = static_cast<unsigned char>(c);
          return u >= 0x20 || c == '\n' || c == '\t' || c == '\r';
        });
        if (text) v = std::string(sub);
        else if (auto m = protobuf_value(sub, depth + 1)) v = std::move(*m);
        else v = "(bytes)";
        break;
      }
      default:
        return std::nullopt;
    }
    if (!o.contains(name)) o[name] = std::move(v);
    else {
      if (!o[name].is_array()) o[name] = json::array({o[name]});
      o[name].push_back(std::move(v));
    }
  }
  return o;
}

// A gRPC body (base64 in the recording): its frames (a compressed flag, a 4-byte length, the message),
// the first message read. Compressed: not read.
json grpc_message(const json& body) {
  if (!body.is_object() || !member(body, "base64").is_string()) return json();
  const std::string raw = b64_decode(body["base64"].get<std::string>());
  if (raw.size() < 5) return json::object();
  if (raw[0] != 0) return {{"(compressed)", true}};
  const uint32_t len = static_cast<uint32_t>(static_cast<unsigned char>(raw[1])) << 24 | static_cast<uint32_t>(static_cast<unsigned char>(raw[2])) << 16 |
                       static_cast<uint32_t>(static_cast<unsigned char>(raw[3])) << 8 | static_cast<unsigned char>(raw[4]);
  if (len > raw.size() - 5) return json::object();
  auto m = protobuf_value(std::string_view(raw).substr(5, len));
  return m ? *m : json::object();
}

std::string header_of(const json& rec, const char* side, const std::string& name) {
  const json& h = member(member(rec, side), "headers");
  if (!h.is_object()) return "";
  for (const auto& [k, v] : h.items()) {
    std::string lk = k;
    for (auto& c : lk) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lk == name && v.is_string()) return v.get<std::string>();
  }
  return "";
}

// A SOAP or gRPC call, read into an operation; nullopt for anything else.
std::optional<Enveloped> enveloped(const json& r) {
  const std::string method = text_of(member(r, "method")), path = text_of(member(r, "path"));
  const json& req = member(member(r, "request"), "body");
  const json& resp = member(member(r, "response"), "body");
  // gRPC: POST /package.Service/Method, application/grpc, a binary body.
  const std::string ct = header_of(r, "request", "content-type");
  static const std::regex grpc_path(R"(^/[A-Za-z_][\w.]*/[A-Za-z_]\w*$)");
  if (method == "POST" && (ct.rfind("application/grpc", 0) == 0 || (req.is_object() && member(req, "base64").is_string() && std::regex_match(path, grpc_path)))) {
    const std::string m = path.substr(path.rfind('/') + 1);
    return Enveloped{"grpc " + path.substr(1), "POST " + path + " (gRPC)", noun_of(m), grpc_message(req), grpc_message(resp)};
  }
  // SOAP: an XML envelope; the operation is the first element in its Body.
  if (method == "POST" && req.is_string() && req.get_ref<const std::string&>().find("Envelope") != std::string::npos) {
    std::size_t i = 0;
    const auto env = xml_parse(req.get_ref<const std::string&>(), i);
    const XmlNode* op = env ? soap_operation(*env) : nullptr;
    if (!op) return std::nullopt;
    json answer;
    if (resp.is_string()) {
      std::size_t k = 0;
      const auto renv = xml_parse(resp.get_ref<const std::string&>(), k);
      if (const XmlNode* rop = renv ? soap_operation(*renv) : nullptr) answer = xml_value(*rop);
    }
    return Enveloped{"soap " + op->name, "POST " + template_path(path) + " (SOAP " + op->name + ")", noun_of(op->name), xml_value(*op), answer};
  }
  return std::nullopt;
}

struct RpcCall {
  std::string op;
  std::optional<std::string> model;
  json values;  // null: none
};

// An Odoo-style JSON-RPC call: the operation, its model, and the values or domain it carries.
std::optional<RpcCall> rpc_call(const json& rec) {
  const json& body = member(member(rec, "request"), "body");
  const json& p = member(body, "params");
  if (!p.is_object()) return std::nullopt;
  static const json empty = json::array();
  const json& args = member(p, "args").is_array() ? member(p, "args") : empty;
  const json& service = member(p, "service");
  const json& method = member(p, "method");
  if (service == "object" && (method == "execute_kw" || method == "execute") && args.size() >= 5) {
    RpcCall c{"rpc " + text_of(args[3]) + "." + text_of(args[4]), text_of(args[3]), json()};
    const json rest = args.size() > 5 ? args[5] : json::array();
    if (args[4] == "create" && truthy(rest) && rest.is_array()) {
      if (rest[0].is_object() || rest[0].is_array()) c.values = rest[0];
    } else if (args[4] == "write" && rest.is_array() && rest.size() > 1) {
      c.values = rest[1];
    }
    return c;
  }
  if (service == "common" || service == "db") return RpcCall{"rpc " + text_of(service) + "." + text_of(method), std::nullopt, json()};
  return std::nullopt;
}

// The resource an endpoint is about: its last named segment (orders in /wc/v3/orders/{}). A generic
// collection word ("records", "rows") names no resource of its own: a named segment just before it
// does (VIPs in /docs/{}/tables/VIPs/records); after an id, the word stays.
std::string resource_of(const std::string& path) {
  static const std::set<std::string> generic = {"records", "rows", "items", "entries", "data", "values"};
  std::vector<std::string> segs;
  std::size_t start = 0;
  while (start <= path.size()) {
    const auto end = std::min(path.find('/', start), path.size());
    if (end > start) segs.push_back(path.substr(start, end - start));
    start = end + 1;
  }
  for (auto& sg : segs)  // orders.json, {}.json: the format extension isn't part of the name
    for (const char* e : {".json", ".xml"}) {
      const std::string ext = e;
      if (sg.size() > ext.size() && sg.compare(sg.size() - ext.size(), ext.size(), ext) == 0) sg.resize(sg.size() - ext.size());
    }
  for (std::size_t i = segs.size(); i-- > 0;) {
    if (segs[i] == "{}") continue;
    if (generic.count(segs[i]) && i > 0 && segs[i - 1] != "{}") return segs[i - 1];
    return segs[i];
  }
  return path;
}

// A counter that remembers first-seen order, so ties keep it (as most_common does).
struct Counter {
  std::vector<std::pair<std::string, long long>> items;
  void add(const std::string& k, long long n = 1) {
    for (auto& [key, v] : items) {
      if (key == k) { v += n; return; }
    }
    items.emplace_back(k, n);
  }
  std::vector<std::pair<std::string, long long>> most_common() const {
    auto out = items;
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return out;
  }
};

struct Op {
  long long calls = 0;
  Counter clients;
  std::map<long long, long long> statuses;
  json first, last;
  FieldMap request, response;
  std::set<std::string> query;
  json resource;
  std::string endpoint;               // method and templated path, also for RPC operations
  std::set<std::string> status_sent;  // the status values it sets: what a write does to a record
  // An action on a record (POST /invoices/{id}/pay): the answer is the same record, same id.
  long long action_same_id = 0, action_other = 0;
  std::string action, parent;
  std::map<std::string, long long> errors;  // GraphQL: refusals inside an HTTP 200, by their code
  int gql_rank = 0;                          // GraphQL: how sure the resource is (mutation_type)
  std::vector<double> durations;             // each call's duration_ms, as recorded
};

// /invoices/{}/pay -> ("invoices", "pay", index of the id segment); empty when the path doesn't end
// in "/{}/<name>".
struct ActionShape {
  std::string parent, verb;
  std::size_t id_seg = 0;
};
std::optional<ActionShape> action_shape(const std::string& templated) {
  std::vector<std::string> segs;
  std::size_t start = 0;
  while (start <= templated.size()) {
    const auto end = std::min(templated.find('/', start), templated.size());
    segs.push_back(templated.substr(start, end - start));
    start = end + 1;
  }
  if (segs.size() < 3 || segs.back().empty() || segs.back() == "{}" || segs[segs.size() - 2] != "{}" || segs[segs.size() - 3] == "{}")
    return std::nullopt;
  return ActionShape{segs[segs.size() - 3], segs.back(), segs.size() - 2};
}

std::string path_segment(const std::string& path, std::size_t index) {
  std::size_t start = 0, i = 0;
  while (start <= path.size()) {
    const auto end = std::min(path.find('/', start), path.size());
    if (i++ == index) return path.substr(start, end - start);
    start = end + 1;
  }
  return "";
}

ojson fmap(const FieldMap& m) {
  ojson out = ojson::object();
  for (const auto& [k, v] : m) out[k] = std::vector<std::string>(v.begin(), v.end());
  return out;
}

std::string started_of(const json& r) {
  const json& s = member(r, "started");
  return s.is_string() ? s.get<std::string>() : "";
}

}  // namespace

std::string resource_name(const std::string& templated_path) { return resource_of(templated_path); }

std::optional<EnvelopedCall> enveloped_call(const json& record) {
  const auto e = enveloped(record);
  if (!e) return std::nullopt;
  const bool soap = e->op.rfind("soap ", 0) == 0;
  const std::string operation = soap ? e->op.substr(5) : e->op.substr(e->op.rfind('/') + 1);
  return EnvelopedCall{e->op, e->endpoint, e->resource, operation, soap, e->request, e->response};
}

// Business-style ids (SO00012, INV-2026-0001) have no shape of their own: they're told by
// cardinality, learned from the recordings (learn_id_parents): a place in a path, under one parent,
// where many distinct values with a digit appear. The parents found, as template_path writes them
// ("/orders/"); a segment under one is an id when it has a digit (a word beside the ids, /orders/count,
// has none).
std::set<std::string>& id_parents() {
  static std::set<std::string> parents;
  return parents;
}

bool business_id_candidate(std::string_view s) {
  if (s.size() < 3 || s.size() > 64) return false;
  bool digit = false;
  for (char c : s) {
    if (c >= '0' && c <= '9') digit = true;
    else if (!is_alnum(c) && c != '-' && c != '_' && c != '.') return false;
  }
  return digit;
}

std::string template_path(std::string_view path) {
  std::string out;
  std::size_t start = 0;
  while (true) {
    const auto end = path.find('/', start);
    const std::string_view seg = path.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
    // An id with a format extension (Shopify's /orders/1.json): the id is templated, the extension kept.
    std::string_view base = seg, ext;
    for (std::string_view e : {".json", ".xml"})
      if (seg.size() > e.size() && seg.substr(seg.size() - e.size()) == e) {
        base = seg.substr(0, seg.size() - e.size());
        ext = e;
      }
    const bool learned = !id_parents().empty() && id_parents().count(out) && business_id_candidate(base);
    out += id_segment(base) || learned ? "{}" + std::string(ext) : std::string(seg);
    if (end == std::string_view::npos) break;
    out += '/';
    start = end + 1;
  }
  return out;
}


// ---------------------------------------------------------------------------- lifecycle fields
//
// A record's lifecycle is any field whose name says so (status, state, stage, phase, or a name ending
// in one of them: dealstage, order_status, StageName, lifecycleState), at its top or inside the usual
// wrappers (fields, properties, attributes, data.attributes), holding a short label or a small number.
// "status" is the record's own lifecycle; any other is kept apart under its name.

bool lifecycle_name(std::string n) {
  for (auto& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  n.erase(std::remove(n.begin(), n.end(), '_'), n.end());
  if (n == "statuscode" || n == "httpstatus" || n == "statuses" || n == "states" || n == "stages") return false;
  for (const char* w : {"status", "state", "stage", "phase"}) {
    const std::string s(w);
    if (n == s || (n.size() > s.size() && n.compare(n.size() - s.size(), s.size(), s) == 0)) return true;
  }
  return false;
}

std::optional<std::string> lifecycle_value(const json& v) {
  if (v.is_string()) {
    const std::string& s = v.get_ref<const std::string&>();
    if (s.empty() || s.size() > 40 || std::count(s.begin(), s.end(), ' ') > 3) return std::nullopt;
    return s;
  }
  if (v.is_number_integer() && v.get<long long>() >= 0 && v.get<long long>() < 1000) return v.dump();
  return std::nullopt;
}

// (field, value) for each lifecycle field of one record: "status" first.
std::vector<std::pair<std::string, std::string>> lifecycle_fields(const json& rec) {
  std::vector<std::pair<std::string, std::string>> out;
  if (!rec.is_object()) return out;
  auto scan = [&](const json& o, const std::string& prefix) {
    if (!o.is_object()) return;
    for (const auto& [k, v] : o.items())
      if (lifecycle_name(k))
        if (auto val = lifecycle_value(v)) out.emplace_back(prefix + k, *val);
  };
  scan(rec, "");
  for (const char* w : {"fields", "properties", "attributes"}) scan(member(rec, w), std::string(w) + ".");
  scan(member(member(rec, "data"), "attributes"), "data.attributes.");
  std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return (a.first == "status") > (b.first == "status"); });
  return out;
}

// A record's own id: id, Id, data.id.
json record_id(const json& rec) {
  if (!rec.is_object()) return json();
  for (const char* k : {"id", "Id", "ID"})
    if (rec.contains(k) && (rec[k].is_string() || rec[k].is_number_integer())) return rec[k];
  const json& d = member(rec, "data");
  if (d.is_object() && d.contains("id")) return d["id"];
  return json();
}

// The records in an answer: the answer itself, or a list of them (bare, or under data, list, records,
// results, items).
std::vector<const json*> answered_records(const json& resp) {
  std::vector<const json*> out;
  const json* list = resp.is_array() ? &resp : nullptr;
  if (!list && resp.is_object())
    for (const char* k : {"data", "list", "records", "results", "items"})
      if (resp.contains(k) && resp[k].is_array()) {
        list = &resp[k];
        break;
      }
  if (list) {
    for (const auto& r : *list)
      if (r.is_object()) out.push_back(&r);
  } else if (resp.is_object()) {
    out.push_back(&resp);
  }
  return out;
}

// ---------------------------------------------------------------------------------- GraphQL
//
// One URL, many operations: the meaning is in the body. A request whose body holds a GraphQL
// "query" is read as its operation type and its top-level fields: each field is an operation
// ("mutation productCreate", "query product"), its answer is data[alias or name].

struct GqlField {
  std::string alias, name;
};

// The operation type and the top-level fields of a GraphQL document: the operation named `wanted`
// (a request's operationName), else the first. Fragment definitions are passed over; strings and
// comments are skipped; arguments and sub-selections are stepped over; fragment spreads at the top
// level are left out.
std::pair<std::string, std::vector<GqlField>> graphql_fields(const std::string& q, const std::string& wanted = "") {
  std::string kind = "query";
  std::size_t i = 0;
  auto skip_ws = [&] {
    while (i < q.size()) {
      if (std::isspace(static_cast<unsigned char>(q[i])) || q[i] == ',') ++i;
      else if (q[i] == '#') {
        while (i < q.size() && q[i] != '\n') ++i;
      } else break;
    }
  };
  auto word = [&] {
    const std::size_t b = i;
    while (i < q.size() && (std::isalnum(static_cast<unsigned char>(q[i])) || q[i] == '_')) ++i;
    return q.substr(b, i - b);
  };
  auto skip_string = [&] {  // at a quote
    if (q.compare(i, 3, "\"\"\"") == 0) {
      const auto e = q.find("\"\"\"", i + 3);
      i = e == std::string::npos ? q.size() : e + 3;
      return;
    }
    for (++i; i < q.size() && q[i] != '"'; ++i)
      if (q[i] == '\\') ++i;
    ++i;
  };
  auto skip_group = [&](char open, char close) {  // at `open`
    int depth = 0;
    while (i < q.size()) {
      const char c = q[i];
      if (c == '"') {
        skip_string();
        continue;
      }
      if (c == '#') {
        while (i < q.size() && q[i] != '\n') ++i;
        continue;
      }
      if (c == open) ++depth;
      else if (c == close && --depth == 0) {
        ++i;
        return;
      }
      ++i;
    }
  };
  // The definitions, in order: the wanted operation's (or the first one's) selection set.
  bool found = false;
  while (!found) {
    skip_ws();
    if (i >= q.size()) return {kind, {}};
    std::string k = "query", name;
    if (q[i] != '{') {
      const std::string w = word();
      if (w.empty()) {
        ++i;
        continue;
      }
      if (w == "fragment") {  // a fragment definition: not an operation
        while (i < q.size() && q[i] != '{') ++i;
        if (i < q.size()) skip_group('{', '}');
        continue;
      }
      if (w == "mutation" || w == "subscription" || w == "query") k = w;
      skip_ws();
      if (i < q.size() && (std::isalpha(static_cast<unsigned char>(q[i])) || q[i] == '_')) name = word();
      while (i < q.size() && q[i] != '{') {  // variables, directives
        if (q[i] == '(') skip_group('(', ')');
        else if (q[i] == '"') skip_string();
        else ++i;
      }
    }
    if (i >= q.size()) return {kind, {}};
    if (!wanted.empty() && name != wanted) {
      skip_group('{', '}');
      continue;
    }
    kind = k;
    found = true;
  }
  std::vector<GqlField> out;
  ++i;  // into the selection set
  while (true) {
    skip_ws();
    if (i >= q.size() || q[i] == '}') break;
    if (q.compare(i, 3, "...") == 0) {  // a fragment spread or inline fragment: not a field
      i += 3;
      skip_ws();
      word();
      while (i < q.size() && q[i] != '{' && q[i] != '}' && !std::isalpha(static_cast<unsigned char>(q[i]))) ++i;
      if (i < q.size() && q[i] == '{') skip_group('{', '}');
      continue;
    }
    std::string a = word();
    if (a.empty()) {
      ++i;
      continue;
    }
    skip_ws();
    std::string name = a;
    if (i < q.size() && q[i] == ':') {  // alias: field
      ++i;
      skip_ws();
      name = word();
    }
    skip_ws();
    if (i < q.size() && q[i] == '(') skip_group('(', ')');
    skip_ws();
    while (i < q.size() && q[i] == '@') {  // directives
      ++i;
      word();
      skip_ws();
      if (i < q.size() && q[i] == '(') skip_group('(', ')');
      skip_ws();
    }
    if (i < q.size() && q[i] == '{') skip_group('{', '}');
    if (name != "__typename") out.push_back({a, name});
  }
  return {kind, out};
}

// The record type a global id names: gid://shopify/Product/123 -> Product.
std::string gid_type(const json& v) {
  if (!v.is_string()) return "";
  const std::string& s = v.get_ref<const std::string&>();
  if (s.rfind("gid://", 0) != 0) return "";
  const auto a = s.find('/', 6), b = a == std::string::npos ? a : s.find('/', a + 1);
  return a == std::string::npos || b == std::string::npos ? "" : s.substr(a + 1, b - a - 1);
}

// The first record type in an answer, breadth first: a mutation's payload names the record it made.
std::string first_gid_type(const json& v) {
  std::vector<const json*> level = {&v};
  for (int depth = 0; depth < 5 && !level.empty(); ++depth) {
    std::vector<const json*> next;
    for (const json* x : level) {
      if (x->is_object()) {
        if (x->contains("id"))
          if (const std::string t = gid_type((*x)["id"]); !t.empty()) return t;
        for (const auto& [k, c] : x->items())
          if (k != "userErrors" && (c.is_object() || c.is_array())) next.push_back(&c);
      } else if (x->is_array()) {
        for (const auto& c : *x) next.push_back(&c);
      }
    }
    level = std::move(next);
  }
  return "";
}

// A query field's type from its name: products, product -> Product; productVariants -> ProductVariant.
std::string type_of_field(std::string f) {
  if (f.size() > 1 && f.back() == 's' && f[f.size() - 2] != 's') f.pop_back();
  if (!f.empty()) f[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(f[0])));
  return f;
}

// A mutation's type from its name, when its answer names none (it was refused): the verb is the last
// word (customerCreate -> Customer, productVariantsBulkCreate -> ProductVariant).
std::string type_of_mutation(const std::string& f) {
  std::size_t cut = f.size();
  for (std::size_t i = f.size(); i-- > 1;)
    if (std::isupper(static_cast<unsigned char>(f[i]))) {
      cut = i;
      break;
    }
  std::string base = f.substr(0, cut);
  if (base.size() > 4 && base.compare(base.size() - 4, 4, "Bulk") == 0) base.resize(base.size() - 4);
  return type_of_field(base.empty() ? f : base);
}

// The camel-case words of a name: orderMarkAsPaid -> order, Mark, As, Paid.
std::vector<std::string> camel_words(const std::string& f) {
  std::vector<std::string> out;
  std::string w;
  for (char c : f) {
    if (std::isupper(static_cast<unsigned char>(c)) && !w.empty()) {
      out.push_back(w);
      w.clear();
    }
    w += c;
  }
  if (!w.empty()) out.push_back(w);
  return out;
}

// The record type a mutation acts on, and how sure that is (higher is better):
//   4  the answer has a key named after the mutation (refundCreate -> refund {id}, orderMarkAsPaid -> order {id})
//   3  a global id the call names in its arguments (orderCancel(orderId: gid://.../Order/1))
//   2  the first global id in the answer
//   1  the mutation's name alone (it was refused, and nothing else says)
std::pair<std::string, int> mutation_type(const std::string& field, const json& answer, const json& variables) {
  const auto words = camel_words(field);
  if (answer.is_object())
    for (std::size_t k = words.size(); k-- > 1;) {
      std::string key;
      for (std::size_t i = 0; i < k; ++i) key += words[i];
      if (answer.contains(key)) {
        const std::string t = first_gid_type(answer[key]);
        if (!t.empty()) return {t, 4};
      }
    }
  // A global id named by the call itself: a top-level argument, or an id inside its input object.
  if (variables.is_object())
    for (const auto& [k, v] : variables.items()) {
      if (const std::string t = gid_type(v); !t.empty()) return {t, 3};
      if (v.is_object() && v.contains("id"))
        if (const std::string t = gid_type(v["id"]); !t.empty()) return {t, 3};
    }
  if (const std::string t = first_gid_type(answer); !t.empty()) return {t, 2};
  return {type_of_mutation(field), 1};
}

// Every record in an answer with a global id and a status: (type, id, status).
void gid_statuses(const json& v, std::vector<std::tuple<std::string, std::string, std::string>>& out, int depth = 0) {
  if (depth > 8) return;
  if (v.is_object()) {
    if (v.contains("id"))
      if (const std::string t = gid_type(v["id"]); !t.empty())
        // The same rule as REST (lifecycle_name): "status" is the record's own lifecycle; any other
        // lifecycle field (an order's displayFinancialStatus) is kept apart under its name.
        for (const auto& [k, sv] : v.items())
          if (lifecycle_name(k))
            if (auto val = lifecycle_value(sv)) out.emplace_back(k == "status" ? t : t + "." + k, v["id"].get<std::string>(), *val);
    for (const auto& [k, c] : v.items()) gid_statuses(c, out, depth + 1);
  } else if (v.is_array()) {
    for (const auto& c : v) gid_statuses(c, out, depth + 1);
  }
}

ojson learn_spec(const std::vector<json>& records) {
  std::vector<const json*> recs;
  for (const auto& r : records) recs.push_back(&r);
  return learn_spec_of(std::move(recs));
}

ojson learn_spec_of(std::vector<const json*> recs) {
  std::stable_sort(recs.begin(), recs.end(), [](const json* a, const json* b) { return started_of(*a) < started_of(*b); });

  std::vector<std::pair<std::string, Op>> ops;  // first-seen order
  std::map<std::string, FieldMap> resources;
  // resource -> record id -> statuses in order (first-seen order at both levels)
  std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::vector<std::string>>>>> states;
  std::map<std::string, std::map<std::string, long long>> seen_statuses;  // resource -> status -> records
  std::map<std::string, std::set<std::string>> counted;                    // "resource|id" -> statuses counted
  std::unordered_map<std::string, std::size_t> op_index;                    // operation -> its place in ops
  std::unordered_map<std::string, std::size_t> state_index;                 // resource -> its place in states
  std::unordered_map<std::string, std::unordered_map<std::string, std::size_t>> record_index;  // resource -> id -> place

  // A record's lifecycle value, over time. Indexed, not searched: a linear search per record made
  // this quadratic in the records seen. REST, RPC and GraphQL all go through it.
  auto track = [&](const std::string& key_res, const std::string& id, const std::string& st) {
    auto [rit, new_res] = state_index.try_emplace(key_res, states.size());
    if (new_res) states.emplace_back(key_res, std::vector<std::pair<std::string, std::vector<std::string>>>{});
    auto& by_id = states[rit->second].second;
    auto [iit_i, new_id] = record_index[key_res].try_emplace(id, by_id.size());
    if (new_id) by_id.emplace_back(id, std::vector<std::string>{});
    auto& seq = by_id[iit_i->second].second;
    if (seq.empty() || seq.back() != st) seq.push_back(st);
    if (counted[key_res + "|" + id].insert(st).second) seen_statuses[key_res][st]++;  // each record once per status
  };

  for (const json* rp : recs) {
    const json& r = *rp;
    // GraphQL: each top-level field of an operation is an operation of its own. A request carries one
    // operation (a body with a query; a persisted query, a hash and no text; or the URL's query
    // parameters, for GET), or a batch: an array of them, answered by an array in the same order.
    {
      static const json kNull;
      const json& rbody = member(r.at("request"), "body");
      const json& rresp = member(r.at("response"), "body");
      const std::string method = r.at("method").get<std::string>();
      auto is_gql = [](const json& b) {
        return b.is_object() && (member(b, "query").is_string() || member(member(b, "extensions"), "persistedQuery").is_object());
      };
      std::vector<std::pair<json, const json*>> docs;  // (an operation as sent, its answer)
      if (method == "POST" && is_gql(rbody)) {
        docs.emplace_back(rbody, &rresp);
      } else if (method == "POST" && rbody.is_array() && !rbody.empty() && is_gql(rbody[0])) {
        for (std::size_t k = 0; k < rbody.size(); ++k)
          docs.emplace_back(rbody[k], rresp.is_array() && k < rresp.size() ? &rresp[k] : &kNull);
      } else if (method == "GET") {
        const json& qp = member(r, "query");
        if (member(qp, "query").is_string() || member(qp, "extensions").is_string()) {
          json b = json::object();
          for (const char* k : {"query", "operationName"})
            if (member(qp, k).is_string()) b[k] = qp[k];
          for (const char* k : {"variables", "extensions"})  // JSON in the URL
            if (member(qp, k).is_string()) {
              json v = json::parse(qp[k].get<std::string>(), nullptr, false);
              if (!v.is_discarded()) b[k] = v;
            }
          if (is_gql(b)) docs.emplace_back(std::move(b), &rresp);
        }
      }
      bool handled = false;
      for (const auto& [body, ansp] : docs) {
        const json& whole = *ansp;
        const std::string opname = member(body, "operationName").is_string() ? body["operationName"].get<std::string>() : "";
        std::string kind;
        std::vector<GqlField> fields;
        bool persisted = false;
        const json& data = member(whole, "data");
        if (member(body, "query").is_string()) {
          std::tie(kind, fields) = graphql_fields(body["query"].get<std::string>(), opname);
        } else {
          // A persisted query: no text, only its hash. Its fields are the answer's data keys (else its
          // name), and whether it reads or writes is guessed from its name, and said to be.
          persisted = true;
          std::string n = opname;
          for (auto& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
          kind = "query";
          for (const char* v : {"create", "update", "delete", "remove", "add", "set", "insert", "upsert", "cancel", "mark", "submit", "send", "post", "put"})
            if (n.rfind(v, 0) == 0) kind = "mutation";
          if (data.is_object())
            for (const auto& [k, _] : data.items()) fields.push_back({k, k});
          if (fields.empty()) {
            const std::string hash = text_of(member(member(member(body, "extensions"), "persistedQuery"), "sha256Hash"));
            const std::string nm = !opname.empty() ? opname : "persisted_" + hash.substr(0, 8);
            fields.push_back({nm, nm});
          }
        }
        for (const auto& f : fields) {
          const std::string op = kind + " " + f.name;
          const json& answer = member(data, f.alias.c_str());
          const auto [type, rank] = kind == "mutation" ? mutation_type(f.name, answer, member(body, "variables"))
                                                       : std::pair<std::string, int>{type_of_field(f.name), 3};
          static const char* kFrom[] = {"", "the mutation's name", "the first id in the answer", "the ids the call names", "the answer, named after the mutation"};
          const auto found = op_index.find(op);
          auto it = found == op_index.end() ? ops.end() : ops.begin() + static_cast<std::ptrdiff_t>(found->second);
          if (it == ops.end()) {
            op_index[op] = ops.size();
            Op o;
            o.first = member(r, "started");
            o.resource = type;
            o.endpoint = method + " " + template_path(r.at("path").get<std::string>()) + " (GraphQL " + kind +
                         (persisted ? ", persisted: no text, its kind guessed from its name" : "") + ")";
            o.gql_rank = 0;
            ops.emplace_back(op, std::move(o));
            it = std::prev(ops.end());
          }
          Op& o = it->second;
          if (rank > o.gql_rank) {  // better evidence than before: a later call can correct the first
            o.gql_rank = rank;
            o.resource = type;
            o.parent = kind == "mutation" ? kFrom[rank] : "the field's name";
          }
          ++o.calls;
          const json& client = member(r, "client");
          o.clients.add(truthy(client) ? text_of(client) : "unknown");
          o.statuses[r.at("response").at("status").get<long long>()]++;
          if (member(r, "duration_ms").is_number()) o.durations.push_back(member(r, "duration_ms").get<double>());
          o.last = member(r, "started");
          if (member(body, "variables").is_object()) fields_of(body["variables"], "", o.request);
          // A GraphQL refusal comes back as HTTP 200, with the error in the body: its path names the
          // field; an error with no path (a whole request refused: authentication, a bad document)
          // refuses every field of it.
          for (const auto& e : member(whole, "errors")) {
            const json& path = member(e, "path");
            if (path.is_array() && !path.empty() && text_of(path[0]) != f.alias) continue;
            const json& code = member(member(e, "extensions"), "code");
            o.errors[code.is_string() ? code.get<std::string>() : "error"]++;
          }
          if (answer.is_object() || answer.is_array()) {
            fields_of(answer, "", o.response);
            FieldMap fm;
            fields_of(answer, "", fm);
            for (const auto& [k, kinds] : fm) resources[type][k].insert(kinds.begin(), kinds.end());
          }
          std::vector<std::tuple<std::string, std::string, std::string>> sts;
          gid_statuses(answer, sts);
          for (const auto& [t, id, st] : sts) track(t, id, st);
        }
        handled = handled || !fields.empty();
      }
      if (handled) continue;
    }
    const auto call = rpc_call(r);
    const auto env = call ? std::nullopt : enveloped(r);
    std::string op;
    json values;
    json resource;
    std::string endpoint = r.at("method").get<std::string>() + " " + template_path(r.at("path").get<std::string>());
    if (call) {
      op = call->op;
      if (call->model) resource = *call->model;
      values = call->values;
    } else if (env) {  // SOAP, gRPC: the operation inside the body
      op = env->op;
      endpoint = env->endpoint;
      resource = env->resource;
      values = env->request;
    } else {
      const std::string path = template_path(r.at("path").get<std::string>());
      const std::string method = r.at("method").get<std::string>();
      op = method + " " + path;
      resource = resource_of(path);
      if (method == "POST" || method == "PUT" || method == "PATCH") values = member(r.at("request"), "body");
    }
    auto it = [&] {
      const auto f = op_index.find(op);
      return f == op_index.end() ? ops.end() : ops.begin() + static_cast<std::ptrdiff_t>(f->second);
    }();
    if (it == ops.end()) {
      op_index[op] = ops.size();
      Op o;
      o.first = member(r, "started");
      o.resource = resource;
      o.endpoint = endpoint;
      ops.emplace_back(op, std::move(o));
      it = std::prev(ops.end());
    }
    Op& o = it->second;
    ++o.calls;
    const json& client = member(r, "client");
    o.clients.add(truthy(client) ? text_of(client) : "unknown");
    o.statuses[r.at("response").at("status").get<long long>()]++;
    if (member(r, "duration_ms").is_number()) o.durations.push_back(member(r, "duration_ms").get<double>());
    o.last = member(r, "started");
    const json& query = member(r, "query");
    if (query.is_object()) {
      for (const auto& [k, v] : query.items()) {
        (void)v;
        o.query.insert(k);
      }
    }
    const json& sent_status = member(member(r.at("request"), "body"), "status");
    if (!call && sent_status.is_string()) o.status_sent.insert(sent_status.get<std::string>());
    bool has_resource = resource.is_string() && !resource.get<std::string>().empty();
    std::string res = has_resource ? resource.get<std::string>() : "";
    // An action on a record: the path ends in /{id}/<verb>, and the answer is that same record.
    if (!call) {
      const std::string templated = template_path(r.at("path").get<std::string>());
      if (const auto shape = action_shape(templated)) {
        const json& body = member(r.at("response"), "body");
        const std::string raw_id = path_segment(r.at("path").get<std::string>(), shape->id_seg);
        if (body.is_object() && body.contains("id") && text_of(body["id"]) == raw_id) {
          ++o.action_same_id;
          o.action = shape->verb;
          o.parent = shape->parent;
          res = shape->parent;  // its fields and statuses are the parent record's
          has_resource = true;
        } else if (r.at("response").at("status").get<long long>() < 300) {
          ++o.action_other;
        }
      }
    }
    if (!values.is_null()) {
      fields_of(values, "", o.request);
      if (has_resource) {
        FieldMap f;
        fields_of(values, "", f);
        for (const auto& [k, kinds] : f) resources[res][k].insert(kinds.begin(), kinds.end());
      }
    }
    json resp = env ? env->response : member(r.at("response"), "body");
    if (call && resp.is_object() && resp.contains("result")) resp = resp["result"];
    if (resp.is_object() || resp.is_array()) {
      fields_of(resp, "", o.response);
      if (has_resource && !call) {
        FieldMap f;
        fields_of(resp, "", f);
        for (const auto& [k, kinds] : f) resources[res][k].insert(kinds.begin(), kinds.end());
      }
    }
    // Lifecycles: each record's lifecycle fields as sent or returned, over time.
    if (!call) {
      const json& body = member(r.at("request"), "body");
      const std::string raw_path = r.at("path").get<std::string>();
      const std::string templ = template_path(raw_path);
      std::string path_id;  // the record a PUT /orders/{id} names
      if (templ.size() >= 3 && templ.compare(templ.size() - 3, 3, "/{}") == 0) path_id = raw_path.substr(raw_path.find_last_of('/') + 1);
      auto key_for = [&](const std::string& field) { return field == "status" ? res : res + "." + field; };
      // What was sent: the record named by the answer or the path.
      const auto sent = lifecycle_fields(body);
      json rid = record_id(resp);
      std::string sent_id = !rid.is_null() ? text_of(rid) : path_id;
      if (!sent_id.empty())
        for (const auto& [f, v] : sent) track(key_for(f), sent_id, v);
      // What was answered: every record in it, unless the request already set that field.
      std::set<std::string> sent_fields;
      for (const auto& [f, v] : sent) sent_fields.insert(f);
      for (const json* rec : answered_records(resp)) {
        const json id = record_id(*rec);
        const std::string rid_text = !id.is_null() ? text_of(id) : (answered_records(resp).size() == 1 ? path_id : "");
        if (rid_text.empty()) continue;
        for (const auto& [f, v] : lifecycle_fields(*rec))
          if (!(rid_text == sent_id && sent_fields.count(f))) track(key_for(f), rid_text, v);
      }
    }
  }

  ojson spec = ojson::object();
  spec["spec_version"] = "0.1";
  std::vector<const std::pair<std::string, Op>*> order;
  for (const auto& p : ops) order.push_back(&p);
  std::stable_sort(order.begin(), order.end(), [](const auto* a, const auto* b) { return a->second.calls > b->second.calls; });
  ojson operations = ojson::object();
  for (const auto* p : order) {
    const Op& o = p->second;
    ojson clients = ojson::object(), statuses = ojson::object();
    for (const auto& [c, n] : o.clients.most_common()) clients[c] = n;
    for (const auto& [s, n] : o.statuses) statuses[std::to_string(s)] = n;
    ojson e = ojson::object();
    e["calls"] = o.calls;
    e["clients"] = clients;
    e["statuses"] = statuses;
    if (!o.durations.empty()) {  // how long a call took, as recorded: the evidence for a slowness threshold
      std::vector<double> d = o.durations;
      std::sort(d.begin(), d.end());
      auto at = [&](double q) { return d[std::min(d.size() - 1, static_cast<std::size_t>(q * static_cast<double>(d.size() - 1) + 0.5))]; };
      e["duration_ms"] = {{"median", std::round(at(0.5) * 10) / 10}, {"p95", std::round(at(0.95) * 10) / 10}, {"max", std::round(d.back() * 10) / 10}};
    }
    e["first_seen"] = ojson::parse(o.first.dump());
    e["last_seen"] = ojson::parse(o.last.dump());
    if (o.endpoint.find("(GraphQL") != std::string::npos) e["resource_from"] = o.parent;
    // Every answer with a comparable id was the same record: an action on its parent.
    if (o.action_same_id > 0 && o.action_other == 0) {
      e["resource"] = o.parent;
      e["action"] = o.action;
    } else {
      e["resource"] = ojson::parse(o.resource.dump());
    }
    e["query"] = std::vector<std::string>(o.query.begin(), o.query.end());
    e["endpoint"] = o.endpoint;
    e["status_sent"] = std::vector<std::string>(o.status_sent.begin(), o.status_sent.end());
    if (!o.errors.empty()) {
      ojson errs = ojson::object();
      for (const auto& [c, n] : o.errors) errs[c] = n;
      e["errors"] = errs;  // GraphQL refusals inside an HTTP 200
      e["always_refused"] = [&] {
        long long n = 0;
        for (const auto& [c, k] : o.errors) n += k;
        return n >= o.calls;
      }();
    }
    e["request_fields"] = fmap(o.request);
    e["response_fields"] = fmap(o.response);
    operations[p->first] = e;
  }
  spec["operations"] = operations;
  ojson res = ojson::object();
  for (const auto& [name, f] : resources) res[name] = fmap(f);
  spec["resources"] = res;
  ojson transitions = ojson::object();
  for (const auto& [name, by_id] : states) {
    Counter t;
    for (const auto& [id, seq] : by_id) {
      (void)id;
      for (std::size_t i = 1; i < seq.size(); ++i) t.add(seq[i - 1] + " -> " + seq[i]);
    }
    if (t.items.empty()) continue;
    ojson m = ojson::object();
    for (const auto& [k, n] : t.most_common()) m[k] = n;
    transitions[name] = m;
  }
  spec["status_changes"] = transitions;
  ojson seen = ojson::object();
  for (const auto& [name, sts] : seen_statuses) {
    ojson m = ojson::object();
    for (const auto& [st, n] : sts) m[st] = n;
    seen[name] = m;
  }
  spec["statuses_seen"] = seen;  // every status a record type was seen in, with how many records
  return spec;
}

namespace {

struct Webhook {
  std::string flow, name, method, path;
};

// Every webhook-triggered flow in a folder of exported automation flows.
std::vector<Webhook> n8n_webhooks(const std::filesystem::path& folder) {
  std::vector<std::filesystem::path> files;
  for (const auto& e : std::filesystem::directory_iterator(folder)) {
    if (e.is_regular_file() && e.path().extension() == ".json") files.push_back(e.path());
  }
  std::sort(files.begin(), files.end());
  std::vector<Webhook> out;
  for (const auto& f : files) {
    std::ifstream in(f);
    json wf;
    try {
      wf = json::parse(in);
    } catch (const json::exception&) {
      continue;
    }
    if (!wf.is_object()) continue;
    for (const auto& n : member(wf, "nodes").is_array() ? member(wf, "nodes") : json::array()) {
      const json& type = member(n, "type");
      if (!type.is_string() || !type.get<std::string>().ends_with(".webhook")) continue;
      const json& p = member(n, "parameters");
      const json& id = member(wf, "id");
      const json& name = member(wf, "name");
      const json& method = member(p, "httpMethod");
      const json& path = member(p, "path");
      out.push_back({truthy(id) ? text_of(id) : f.filename().string(), name.is_null() ? "" : text_of(name),
                     method.is_null() ? "GET" : text_of(method), path.is_null() ? "" : text_of(path)});
    }
  }
  return out;
}

std::string join(const std::vector<std::string>& parts, const std::string& sep) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) out += (i ? sep : "") + parts[i];
  return out;
}

}  // namespace

void note_skipped_lines(const std::filesystem::path& file, std::size_t skipped, std::size_t first) {
  static std::set<std::string> said;  // once per file and count: a model reads the recordings several times
  if (!skipped) return;
  const std::string key = file.string() + "|" + std::to_string(skipped);
  if (!said.insert(key).second) return;
  std::cerr << "warning: " << file.string() << ": " << skipped << " unreadable line" << (skipped == 1 ? "" : "s")
            << " skipped (cut short or not a recording; the first at line " << first << ")\n";
}

std::map<std::string, std::vector<json>> load_recordings(const InferOptions& opts, std::size_t* harness) {
  if (!std::filesystem::is_directory(opts.recordings)) {
    throw IrError(opts.recordings.string() + ": not a folder of recordings");
  }
  std::vector<std::filesystem::path> files;
  for (const auto& e : std::filesystem::directory_iterator(opts.recordings)) {
    if (e.is_regular_file() && e.path().extension() == ".jsonl") files.push_back(e.path());
  }
  std::sort(files.begin(), files.end());

  std::map<std::string, std::vector<json>> by_tool;
  std::map<std::string, std::unordered_set<std::size_t>> seen_items;  // per tool and endpoint: list items already kept (by content)
  for (const auto& f : files) {
    std::ifstream in(f);
    if (!in) throw IrError(f.string() + ": cannot open");
    std::string line;
    std::size_t lineno = 0, skipped = 0, first_skipped = 0;
    while (std::getline(in, line)) {
      ++lineno;
      if (line.find_first_not_of(" \t\r\n") == std::string::npos) continue;
      json r = json::parse(line, nullptr, false);
      if (r.is_discarded() || !r.is_object() || !member(r, "tool").is_string()) {
        // A line cut short (the recorder stopped mid-write) or garbled: skipped and counted, never fatal.
        if (!skipped++) first_skipped = lineno;
        continue;
      }
      if (truthy(member(r, "harness"))) {  // Optum's own loading and checking tools: not the company's behaviour
        if (harness) ++*harness;
        continue;
      }
      const std::string tool = r["tool"].get<std::string>();
      if (!opts.tools.empty() && !opts.tools.count(tool)) continue;
      if (!opts.clients.empty() && !opts.clients.count(text_of(member(r, "client")))) continue;
      // A list answered again and again (a poll of every order) repeats the same items: an item
      // exactly like one this tool already answered with is dropped, and counted on the record
      // (items_repeated). What's learned from lists (fields, statuses per record, amounts per case)
      // is the same with one copy; memory isn't (the audit's #7: 11.6 GB on the test company).
      if (r.contains("response") && r["response"].is_object() && r["response"].contains("body") && r["response"]["body"].is_array()) {
        json& items = r["response"]["body"];
        // Per endpoint: what a list teaches (its fields) is learned per operation.
        auto& seen = seen_items[tool + " " + text_of(member(r, "method")) + " " + template_path(text_of(member(r, "path")))];
        json kept = json::array();
        std::size_t repeated = 0;
        for (auto& x : items) {
          if (!x.is_object()) {
            kept.push_back(std::move(x));
            continue;
          }
          const std::string text = x.dump();
          if (seen.insert(std::hash<std::string>{}(text) ^ (text.size() * 0x9e3779b97f4a7c15ULL)).second) kept.push_back(std::move(x));
          else ++repeated;
        }
        items = std::move(kept);  // the items were moved into kept, repeated or not
        if (repeated) r["response"]["items_repeated"] = repeated;
      }
      by_tool[tool].push_back(std::move(r));
    }
    note_skipped_lines(f, skipped, first_skipped);
  }
  // The terms: a system that may not be observed is learned nothing from. Only "allowed" lets it be:
  // forbidden, unclear, or no terms recorded (nobody has read them yet) withhold it.
  if (opts.deployment.is_object())
    for (auto it = by_tool.begin(); it != by_tool.end();) {
      if (terms_for(opts.deployment, it->first, "observe") != "allowed") {
        if (opts.withheld) opts.withheld->push_back(it->first);
        it = by_tool.erase(it);
      } else {
        ++it;
      }
    }
  learn_id_parents(by_tool);
  return by_tool;
}

std::string terms_for(const json& deployment, const std::string& system, const std::string& use) {
  const json& sys = member(member(deployment, "systems"), system.c_str());
  const json& terms = member(sys, "terms");
  if (!terms.is_object()) return "not recorded";
  const std::string v = text_of(member(terms, use.c_str()));
  return v == "allowed" ? "allowed" : "forbidden";  // unclear, missing or anything else: forbidden
}

void learn_id_parents(const std::map<std::string, std::vector<json>>& by_tool) {
  // Per parent (as templated so far), the distinct values below it that could be ids; a parent with
  // five or more holds ids. Again, a level deeper, until nothing new is found (/orders/SO1/lines/L7).
  constexpr std::size_t kMany = 5;
  for (int round = 0; round < 6; ++round) {
    std::map<std::string, std::set<std::string>> below;
    for (const auto& [tool, recs] : by_tool) {
      for (const auto& r : recs) {
        const json& p = member(r, "path");
        if (!p.is_string()) continue;
        const std::string& raw = p.get_ref<const std::string&>();
        const std::string path = raw.substr(0, raw.find('?'));
        for (std::size_t pos = path.find('/'); pos != std::string::npos && pos + 1 < path.size(); pos = path.find('/', pos + 1)) {
          const auto end = path.find('/', pos + 1);
          std::string seg = path.substr(pos + 1, end == std::string::npos ? std::string::npos : end - pos - 1);
          for (const char* e : {".json", ".xml"})
            if (seg.size() > std::strlen(e) && seg.compare(seg.size() - std::strlen(e), std::strlen(e), e) == 0) seg.resize(seg.size() - std::strlen(e));
          if (!business_id_candidate(seg) || id_segment(seg)) continue;
          const std::string parent = template_path(std::string_view(path).substr(0, pos + 1));
          if (!id_parents().count(parent)) below[parent].insert(seg);
        }
      }
    }
    bool found = false;
    for (const auto& [parent, values] : below)
      if (values.size() >= kMany) found = id_parents().insert(parent).second || found;
    if (!found) break;
  }
}

// The request ids Optum's own harness calls were answered with (they're recorded, marked harness, and
// left out of learning): their events are Optum's, not a person's in the tool's screens.
static std::set<std::string> harness_requests(const std::filesystem::path& recordings, const std::string& tool) {
  std::set<std::string> out;
  std::ifstream in(recordings / (tool + ".jsonl"));
  std::string line;
  while (std::getline(in, line)) {
    if (line.find("\"harness\"") == std::string::npos) continue;
    json r = json::parse(line, nullptr, false);
    if (r.is_discarded() || !truthy(member(r, "harness"))) continue;
    const json& h = member(member(r, "response"), "headers");
    for (const char* k : {"request-id", "x-request-id"})
      if (member(h, k).is_string()) out.insert(h[k].get<std::string>());
  }
  return out;
}

InferResult infer(const InferOptions& opts) {
  std::size_t harness = 0;
  const auto by_tool = load_recordings(opts, &harness);
  return infer(opts, by_tool, harness);
}

InferResult infer(const InferOptions& opts, const std::map<std::string, std::vector<json>>& by_tool, std::size_t harness) {
  InferResult result;
  result.harness = harness;

  std::vector<std::string> times;
  for (const auto& [tool, recs] : by_tool) {
    (void)tool;
    result.calls += recs.size();
    for (const auto& r : recs) {
      if (truthy(member(r, "started"))) times.push_back(text_of(r["started"]));
    }
  }
  std::sort(times.begin(), times.end());
  const ojson window = times.empty() ? ojson::array({nullptr, nullptr}) : ojson::array({times.front(), times.back()});
  const std::string from = times.empty() ? "None" : times.front(), to = times.empty() ? "None" : times.back();

  std::vector<std::string> md = {"# Behaviour specs, learned from recorded traffic", ""};
  std::vector<std::string> counts;
  for (const auto& [tool, recs] : by_tool) counts.push_back(tool + " " + std::to_string(recs.size()) + " calls");
  md.push_back("Recorded from " + from + " to " + to + ": " + join(counts, ", ") + ". Left out: " +
               std::to_string(result.harness) + " calls from Optum's own harness (loading, checks).");
  md.push_back("");
  // The event feeds, by tool.
  std::map<std::string, std::vector<json>> events;
  if (!opts.events.empty()) {
    std::ifstream ein(opts.events);
    if (!ein) throw IrError(opts.events.string() + ": cannot open");
    std::string line;
    for (int n = 1; std::getline(ein, line); ++n) {
      if (line.empty()) continue;
      try {
        json e = json::parse(line);
        events[member(e, "tool").is_string() ? e["tool"].get<std::string>() : "unknown"].push_back(std::move(e));
      } catch (const json::exception& ex) {
        throw IrError(opts.events.string() + ":" + std::to_string(n) + ": invalid JSON: " + ex.what());
      }
    }
  }
  for (const auto& [tool, recs] : by_tool) {
    try {
      ojson spec = learn_spec(recs);
      spec["tool"] = tool;
      // The tool's own writes: from its event feed, each attributed to a recorded call (its request
      // id is one the recordings answered with), a call that wasn't recorded, or the tool itself.
      if (const auto eit = events.find(tool); eit != events.end()) {
        std::set<std::string> recorded_requests;
        for (const auto& r : recs) {
          const json& h = member(r.at("response"), "headers");
          for (const char* k : {"request-id", "x-request-id"})
            if (member(h, k).is_string()) recorded_requests.insert(h[k].get<std::string>());
        }
        const std::set<std::string> ours = harness_requests(opts.recordings, tool);
        std::map<std::string, std::array<long long, 4>> by_type;  // type -> recorded call, other call, tool itself, Optum's harness
        std::map<std::string, std::map<std::string, long long>> ev_statuses;
        std::set<std::string> counted;
        long long by_tool_itself = 0;
        for (const auto& e : eit->second) {
          const std::string req = member(e, "request").is_string() ? e["request"].get<std::string>() : "";
          const int cause = req.empty() ? 2 : recorded_requests.count(req) ? 0 : ours.count(req) ? 3 : 1;
          by_type[text_of(member(e, "type"))][cause]++;
          if (cause == 2) ++by_tool_itself;
          if (member(e, "status").is_string() && member(e, "resource").is_string()) {
            const std::string res = e["resource"].get<std::string>(), st = e["status"].get<std::string>();
            if (counted.insert(res + "|" + text_of(member(e, "record")) + "|" + st).second) ev_statuses[res][st]++;
          }
        }
        ojson bt = ojson::object();
        for (const auto& [t, c] : by_type)
          bt[t] = {{"by_a_recorded_call", c[0]}, {"by_a_call_not_recorded", c[1]}, {"by_the_tool_itself", c[2]}, {"by_optums_harness", c[3]}};
        ojson es = ojson::object();
        for (const auto& [res, sts] : ev_statuses) {
          ojson m = ojson::object();
          for (const auto& [st, n] : sts) m[st] = n;
          es[res] = m;
        }
        spec["own_writes"] = {{"observed", true},
                              {"events", static_cast<long long>(eit->second.size())},
                              {"by_the_tool_itself", by_tool_itself},
                              {"by_type", bt},
                              {"statuses_seen_in_events", es},
                              {"rule", "from the tool's event feed: an event carrying the id of a request the recordings answered with was "
                                       "caused by a recorded call; one of Optum's own harness calls, by Optum; another request id, by a call made outside the recorder (a person in "
                                       "the tool's own screens, another integration); no request, by the tool itself (a renewal, a retry, "
                                       "an automation)"}};
      } else {
        spec["own_writes"] = {{"observed", false},
                              {"note", "no event feed given: writes the tool makes by itself (renewals, retries, automations, "
                                       "scheduled jobs) never show in the company's traffic, so they aren't seen here. Give its "
                                       "event feed or audit log (--events) to see them"}};
      }
      md.insert(md.end(), {"## " + tool, "", "| Operation | Calls | By | Statuses |", "|---|---|---|---|"});
      for (const auto& [op, o] : spec["operations"].items()) {
        std::vector<std::string> by, st;
        for (const auto& [c, n] : o["clients"].items()) by.push_back(c + " (" + n.dump() + ")");
        for (const auto& [s, n] : o["statuses"].items()) st.push_back(s + ": " + n.dump());
        md.push_back("| `" + op + "` | " + o["calls"].dump() + " | " + join(by, ", ") + " | " + join(st, ", ") + " |");
      }
      if (!spec["status_changes"].empty()) {
        std::vector<std::string> parts;
        for (const auto& [res, ts] : spec["status_changes"].items()) {
          std::vector<std::string> t;
          for (const auto& [k, n] : ts.items()) t.push_back(k + " (" + n.dump() + ")");
          parts.push_back(res + ": " + join(t, ", "));
        }
        md.push_back("");
        md.push_back("Status changes seen: " + join(parts, "; "));
      }
      md.push_back("");
      result.specs.emplace_back(tool, std::move(spec));
    } catch (const json::exception& e) {
      throw IrError("recordings of " + tool + ": a recording is missing a field or has one of the wrong type (" +
                    e.what() + ")");
    }
  }

  ojson findings = ojson::array();
  if (!opts.n8n.empty()) {
    const auto it = by_tool.find("automation");
    const std::size_t automation_calls = it == by_tool.end() ? 0 : it->second.size();
    std::map<std::string, std::size_t> hits;
    if (it != by_tool.end()) {
      for (const auto& r : it->second) hits[template_path(text_of(member(r, "path")))]++;
    }
    for (const auto& w : n8n_webhooks(opts.n8n)) {
      const std::size_t seen = (hits.count("/webhook/" + w.path) ? hits["/webhook/" + w.path] : 0) +
                               (hits.count("/webhook-test/" + w.path) ? hits["/webhook-test/" + w.path] : 0);
      if (seen) continue;
      ojson f = ojson::object();
      f["kind"] = "never_triggered";
      f["flow"] = "n8n:" + w.flow;
      f["name"] = w.name;
      f["trigger"] = "webhook " + w.method + " /webhook/" + w.path;
      f["calls_seen"] = 0;
      f["window"] = window;
      f["evidence"] = "no call to /webhook/" + w.path + " in " + std::to_string(automation_calls) +
                      " recorded calls to the automation tool";
      findings.push_back(f);
    }
  }
  result.observed = ojson::object();
  result.observed["window"] = window;
  result.observed["findings"] = findings;
  if (!findings.empty()) {
    md.insert(md.end(), {"## Observed findings", ""});
    for (const auto& f : findings) {
      md.push_back("- **" + f["name"].get<std::string>() + "** (`" + f["flow"].get<std::string>() + "`) never ran: " +
                   f["evidence"].get<std::string>() + ", " + from + " to " + to + ".");
    }
  }
  result.markdown = join(md, "\n") + "\n";
  return result;
}

}  // namespace optum
