#include "optum/suite.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <tuple>

#include "optum/infer.hpp"
#include "optum/ir.hpp"

namespace optum {

extern const std::string_view kSuiteHtml;

namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

// A JSON Schema built from field paths ("billing.email", "line_items[].quantity") and their kinds.
struct SchemaNode {
  std::set<std::string> kinds;
  std::map<std::string, SchemaNode> props;  // object properties
  std::unique_ptr<SchemaNode> items;       // list items
};

void insert(SchemaNode& root, const std::string& path, const std::set<std::string>& kinds) {
  SchemaNode* cur = &root;
  std::string seg;
  std::size_t i = 0;
  while (i <= path.size()) {
    if (i == path.size() || path[i] == '.') {
      if (!seg.empty()) {
        bool list = seg.size() > 2 && seg.ends_with("[]");
        const std::string key = list ? seg.substr(0, seg.size() - 2) : seg;
        cur = &cur->props[key];
        if (list) {
          cur->kinds.insert("list");
          if (!cur->items) cur->items = std::make_unique<SchemaNode>();
          cur = cur->items.get();
          cur->kinds.insert("object");
        }
      }
      seg.clear();
    } else {
      seg += path[i];
    }
    ++i;
  }
  cur->kinds.insert(kinds.begin(), kinds.end());
}

ojson to_schema(const SchemaNode& n, int depth = 0) {
  ojson s = ojson::object();
  std::vector<std::string> types;
  for (const auto& k : n.kinds) {
    const std::string t = k == "number" ? "number" : k == "bool" ? "boolean" : k == "list" ? "array" : k == "object" ? "object"
                          : k == "null" ? "null" : "string";
    if (std::find(types.begin(), types.end(), t) == types.end()) types.push_back(t);
  }
  if (!n.props.empty() && std::find(types.begin(), types.end(), "object") == types.end()) types.insert(types.begin(), "object");
  if (types.size() == 1) s["type"] = types[0];
  else if (!types.empty()) s["type"] = types;
  if (!n.props.empty() && depth < 6) {
    ojson props = ojson::object();
    for (const auto& [k, c] : n.props) props[k] = to_schema(c, depth + 1);
    s["properties"] = props;
  }
  if (n.items && depth < 6) s["items"] = to_schema(*n.items, depth + 1);
  return s;
}

SchemaNode node_of(const ojson& fields) {
  SchemaNode root;
  for (const auto& [path, kinds] : fields.items()) {
    std::set<std::string> ks;
    for (const auto& k : kinds) ks.insert(k.get<std::string>());
    insert(root, path, ks);
  }
  return root;
}

std::string ts_type(const SchemaNode& n, int indent) {
  std::vector<std::string> alts;
  for (const auto& k : n.kinds) {
    if (k == "string") alts.push_back("string");
    else if (k == "number") alts.push_back("number");
    else if (k == "bool") alts.push_back("boolean");
    else if (k == "null") alts.push_back("null");
  }
  if (n.kinds.count("list")) alts.push_back(n.items ? "Array<" + ts_type(*n.items, indent) + ">" : "unknown[]");
  if (!n.props.empty()) {
    std::string pad(static_cast<std::size_t>(indent + 2), ' '), end(static_cast<std::size_t>(indent), ' ');
    std::string o = "{\n";
    for (const auto& [k, c] : n.props) {
      const bool ident = std::all_of(k.begin(), k.end(), [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_'; });
      o += pad + (ident ? k : json(k).dump()) + "?: " + ts_type(c, indent + 2) + ";\n";
    }
    alts.insert(alts.begin(), o + end + "}");
  } else if (n.kinds.count("object") && !n.kinds.count("list")) {
    alts.push_back("Record<string, unknown>");
  }
  if (alts.empty()) return "unknown";
  std::string out;
  for (std::size_t i = 0; i < alts.size(); ++i) out += (i ? " | " : "") + alts[i];
  return out;
}

std::string type_name(const std::string& resource) {
  std::string out;
  bool up = true;
  std::string r = resource;
  if (r.size() > 1 && r.back() == 's') r.pop_back();
  for (char c : r) {
    if (!std::isalnum(static_cast<unsigned char>(c))) { up = true; continue; }
    out += up ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
    up = false;
  }
  return out.empty() ? "Record" : out;
}

const char* kMockServer = R"PY(#!/usr/bin/env python3
"""A local mock of the back end, for building and testing screens (optum suite). Generated: do not
edit. It serves the records in data.json (pseudonymised: no real person's data) under the same paths
the real system uses, and enforces the lifecycle Optum learned from the recordings: a status change
the recordings never showed is refused (409), so a screen can't offer a button the back end won't
accept. Changes live in memory only.

    python3 mock_server.py [--port 8099]
"""
import argparse
import http.server
import json
import os
import re

DATA = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "data.json")))


class Mock(http.server.BaseHTTPRequestHandler):
    def find(self):
        for res in DATA["resources"]:
            m = re.fullmatch(re.escape(res["base"]) + r"(?:/([^/]+))?/?", self.path.split("?")[0])
            if m:
                return res, m.group(1)
        return None, None

    def reply(self, status, body):
        raw = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("content-type", "application/json")
        self.send_header("content-length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def do_GET(self):
        res, rid = self.find()
        if not res:
            return self.reply(404, {"error": "no such endpoint in this mock"})
        if rid is None:
            return self.reply(200, list(res["records"].values()))
        rec = res["records"].get(rid)
        return self.reply(200, rec) if rec else self.reply(404, {"error": f"no {res['name']} {rid}"})

    def body(self):
        n = int(self.headers.get("content-length", 0))
        return json.loads(self.rfile.read(n) or b"{}")

    def do_PUT(self):
        res, rid = self.find()
        if not res or rid is None or rid not in res["records"]:
            return self.reply(404, {"error": "no such record"})
        rec, change = res["records"][rid], self.body()
        new = change.get("status")
        if new is not None and new != rec.get("status") and [rec.get("status"), new] not in res["transitions"]:
            return self.reply(409, {"error": f"{rec.get('status')} -> {new} was never seen; allowed from "
                                             f"{rec.get('status')}: {[b for a, b in res['transitions'] if a == rec.get('status')]}"})
        rec.update(change)
        return self.reply(200, rec)

    def do_POST(self):
        res, rid = self.find()
        if not res or rid is not None:
            return self.reply(404, {"error": "no such endpoint in this mock"})
        rec = self.body()
        first = res["states"][0] if res["states"] else None
        if first and rec.get("status", first) != first:
            return self.reply(409, {"error": f"a new record in {res['base']} starts as {first}"})
        new_id = str(max([int(k) for k in res["records"] if k.isdigit()] + [0]) + 1)
        rec = {**rec, "id": int(new_id), **({"status": first} if first else {})}
        res["records"][new_id] = rec
        return self.reply(201, rec)

    def log_message(self, *args):
        pass


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8099)
    port = ap.parse_args().port
    print(f"mock back end on http://127.0.0.1:{port} ({', '.join(r['base'] for r in DATA['resources'])})", flush=True)
    http.server.ThreadingHTTPServer(("127.0.0.1", port), Mock).serve_forever()
)PY";

}  // namespace

std::map<std::string, std::string> build_suite(const SuiteInputs& in) {
  InferOptions io;
  io.recordings = in.recordings;
  const auto by_tool = load_recordings(io);
  ojson openapi = {{"openapi", "3.1.0"},
                   {"info", {{"title", "The operations in use, learned from recorded traffic"}, {"version", "0.1"},
                             {"description", "Generated by optum suite from what the company's tools were seen doing; "
                                             "only operations seen in use are here."}}},
                   {"paths", ojson::object()}};
  std::string ts = "// Generated by optum suite: an interface per entity, from the fields seen in recorded traffic.\n"
                   "// Every field is optional: a field seen once is not a field always there.\n\n";
  ojson usage = ojson::array(), entities = ojson::array(), lifecycles = ojson::array(), resources = ojson::array();
  std::map<std::string, std::size_t> entity_at;
  for (const auto& [tool, recs] : by_tool) {
    const ojson spec = learn_spec(recs);
    for (const auto& [op, o] : spec["operations"].items()) {
      ojson clients = ojson::array();
      for (const auto& [c, n] : o["clients"].items()) clients.push_back(c + " (" + n.dump() + ")");
      usage.push_back({{"system", tool}, {"operation", op}, {"calls", o["calls"]}, {"by", clients}, {"statuses", o["statuses"]}});
      if (op.starts_with("rpc ")) continue;
      const std::string method = op.substr(0, op.find(' '));
      std::string path = op.substr(op.find(' ') + 1);
      for (std::size_t at; (at = path.find("{}")) != std::string::npos;) path.replace(at, 2, "{id}");
      std::string lower = method;
      for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      ojson item = ojson::object();
      item["summary"] = "seen " + o["calls"].dump() + " times in the recordings";
      if (path.find("{id}") != std::string::npos) {
        item["parameters"] = ojson::array({{{"name", "id"}, {"in", "path"}, {"required", true}, {"schema", {{"type", "integer"}}}}});
      }
      if (!o["request_fields"].empty()) {
        item["requestBody"] = {{"content", {{"application/json", {{"schema", to_schema(node_of(o["request_fields"]))}}}}}};
      }
      ojson responses = ojson::object();
      for (const auto& [st, n] : o["statuses"].items()) {
        (void)n;
        responses[st] = {{"description", "seen in the recordings"}};
        if (st.starts_with("2") && !o["response_fields"].empty()) {
          responses[st]["content"] = {{"application/json", {{"schema", to_schema(node_of(o["response_fields"]))}}}};
        }
      }
      item["responses"] = responses;
      if (!openapi["paths"].contains(path)) openapi["paths"][path] = ojson::object();
      openapi["paths"][path][lower] = item;
    }
    for (const auto& [res, fields] : spec["resources"].items()) {
      if (res.find('.') != std::string::npos) continue;  // an RPC model: listed in usage, not typed here
      // The same entity seen by several systems (one event sent to each receiver): one entity, its systems listed.
      if (const auto seen = entity_at.find(type_name(res)); seen != entity_at.end()) {
        entities[seen->second]["system"] = entities[seen->second]["system"].get<std::string>() + ", " + tool;
        continue;
      }
      entity_at[type_name(res)] = entities.size();
      const SchemaNode n = node_of(fields);
      ts += "export interface " + type_name(res) + " " + ts_type(n, 0) + "\n\n";
      entities.push_back({{"system", tool}, {"name", res}, {"type", type_name(res)}, {"fields", static_cast<long long>(fields.size())},
                          {"schema", to_schema(n)}});
      // The mock: the latest pseudonymised version of each record, and the lifecycle.
      ojson lc = spec["status_changes"].contains(res) ? spec["status_changes"][res] : ojson::object();
      // States in lifecycle order: from where records start (a state nothing leads into), breadth
      // first, the busiest change first; the first state is where a new record starts.
      std::vector<std::string> states;
      std::vector<std::tuple<std::string, std::string, long long>> edges;  // most common first (learn_spec's order)
      ojson transitions = ojson::array();
      for (const auto& [t, cnt] : lc.items()) {
        const std::string a = t.substr(0, t.find(" -> ")), b = t.substr(t.find(" -> ") + 4);
        transitions.push_back({a, b});
        edges.emplace_back(a, b, cnt.get<long long>());
      }
      auto seen = [&](const std::string& s) { return std::find(states.begin(), states.end(), s) != states.end(); };
      for (const auto& [a, b, cnt] : edges) {
        (void)b, (void)cnt;
        const bool entered = std::any_of(edges.begin(), edges.end(), [&](const auto& e) { return std::get<1>(e) == a; });
        if (!entered && !seen(a)) states.push_back(a);
      }
      if (states.empty() && !edges.empty()) states.push_back(std::get<0>(edges.front()));  // a pure cycle
      for (std::size_t i = 0; i < states.size(); ++i) {
        for (const auto& [a, b, cnt] : edges) {
          (void)cnt;
          if (a == states[i] && !seen(b)) states.push_back(b);
        }
      }
      for (const auto& [a, b, cnt] : edges) {  // anything not reachable from a start
        (void)cnt;
        if (!seen(a)) states.push_back(a);
        if (!seen(b)) states.push_back(b);
      }
      if (!lc.empty()) lifecycles.push_back({{"system", tool}, {"entity", res}, {"states", states}, {"transitions", lc}});
      std::string res_base;
      for (const auto& [p, v] : openapi["paths"].items()) {
        (void)v;
        if (p.ends_with("/" + res)) res_base = p;
        // Only ever called by id (/orders/{id}): the resource is there all the same.
        if (res_base.empty() && p.ends_with("/" + res + "/{id}")) res_base = p.substr(0, p.size() - 5);
      }
      if (res_base.empty()) continue;
      // Each record's latest version; the mock serves the 50 touched most recently (what's live now, not
      // only what settled long ago).
      std::map<std::string, ojson> latest;
      std::vector<std::string> touched;
      for (const auto& r : recs) {
        if (!r.value("personal", "").starts_with("pseudonymised")) continue;  // never a real person's data
        const json& body = r["response"]["body"];
        auto take = [&](const json& rec) {
          if (!rec.is_object() || !rec.contains("id")) return;
          const std::string key = rec["id"].is_string() ? rec["id"].get<std::string>() : rec["id"].dump();
          latest[key] = ojson::parse(rec.dump());
          touched.erase(std::remove(touched.begin(), touched.end(), key), touched.end());
          touched.push_back(key);
        };
        if (template_path(r.value("path", "")).starts_with(res_base)) {
          if (body.is_array()) {
            for (const auto& x : body) take(x);
          } else {
            take(body);
          }
        }
      }
      ojson records = ojson::object();
      for (std::size_t i = touched.size() > 50 ? touched.size() - 50 : 0; i < touched.size(); ++i) records[touched[i]] = latest[touched[i]];
      resources.push_back({{"name", res}, {"base", res_base}, {"states", states}, {"transitions", transitions}, {"records", records}});
    }
  }
  // What the model found nobody uses.
  ojson never = ojson::array();
  for (const auto& c : in.model.value("components", ojson::array())) {
    const std::string reason = c["replaceability"].value("reason", "");
    if (reason.find("never ran") != std::string::npos) never.push_back({{"component", c["id"]}, {"why", reason}});
  }
  ojson page = {{"usage", usage}, {"entities", entities}, {"lifecycles", lifecycles}, {"never_used", never},
                {"capabilities", in.model.value("capabilities", ojson::array())},
                {"files", {"openapi.json", "types.ts", "mock_server.py", "data.json", "suite.json"}}};
  std::string data = page.dump(-1, ' ', false, ojson::error_handler_t::replace), safe;
  for (char ch : data) safe += ch == '<' ? std::string("\\u003c") : std::string(1, ch);
  std::string html = in.template_html.empty() ? std::string(kSuiteHtml) : in.template_html;
  const auto at = html.find("/*SUITE_DATA*/");
  if (at == std::string::npos) throw IrError("suite template: data marker missing");
  html.replace(at, 14, safe);
  return {{"index.html", html},
          {"openapi.json", openapi.dump(1) + "\n"},
          {"types.ts", ts},
          {"mock_server.py", kMockServer},
          {"data.json", ojson({{"resources", resources}}).dump(1) + "\n"},
          // The page's data on its own: for a front end built on the suite instead of index.html.
          {"suite.json", page.dump(1, ' ', false, ojson::error_handler_t::replace) + "\n"}};
}

}  // namespace optum
