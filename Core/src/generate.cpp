#include "optum/generate.hpp"
#include "optum/check_service.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>

#include "optum/audit.hpp"
#include "optum/ir.hpp"
#include "optum/store.hpp"

namespace optum {

// The hooks every service carries (docs/plans/services-for-teams.md): generated services and the
// feature-service template alike. Each expects SERVICE, ACTOR, PLATFORM (platform() in JS) and DEPENDENCIES.
std::string hooks_python() {
  std::ostringstream py;
  py
    << "# --- the hooks (docs/plans/services-for-teams.md, \"Hooks and monitors\"): health, metrics, logs and\n"
    << "# security events, for the tools IT and security already run. What is done with them is the customer's.\n"
    << "METRICS = {\"cases\": {}, \"calls\": {}, \"errors\": {}, \"seconds\": {}}\n"
    << "METRICS_LOCK = threading.Lock()\n"
    << "\n"
    << "\n"
    << "def log_event(kind, **fields):\n"
    << "    \"\"\"One JSON line on stderr: ids, steps and timings, never a value from a record.\"\"\"\n"
    << "    sys.stderr.write(json.dumps({\"at\": round(time.time(), 3), \"service\": SERVICE, \"kind\": kind, **fields}) + \"\\n\")\n"
    << "    sys.stderr.flush()\n"
    << "\n"
    << "\n"
    << "def security_event(event, **fields):\n"
    << "    log_event(\"security\", event=event, **fields)\n"
    << "\n"
    << "\n"
    << "def count(metric, key, by=1):\n"
    << "    with METRICS_LOCK:\n"
    << "        METRICS[metric][key] = METRICS[metric].get(key, 0) + by\n"
    << "\n"
    << "\n"
    << "def instrumented(system, call):\n"
    << "    \"\"\"A kept system's client, counted and timed per system and operation (its signature kept: replay reads it).\"\"\"\n"
    << "    @functools.wraps(call)\n"
    << "    def wrapped(*args, **kwargs):\n"
    << "        op = system + \" \" + (str(args[0])[:40] if args else \"\")\n"
    << "        start = time.monotonic()\n"
    << "        try:\n"
    << "            return call(*args, **kwargs)\n"
    << "        except Exception as e:\n"
    << "            count(\"errors\", op)\n"
    << "            log_event(\"call_failed\", system=system, operation=op, error=type(e).__name__)\n"
    << "            raise\n"
    << "        finally:\n"
    << "            count(\"calls\", op)\n"
    << "            count(\"seconds\", op, time.monotonic() - start)\n"
    << "    return wrapped\n"
    << "\n"
    << "\n"
    << "def readiness():\n"
    << "    \"\"\"Each dependency checked: the platform's store, and each kept system's address reachable.\"\"\"\n"
    << "    checks = {}\n"
    << "    try:\n"
    << "        with PLATFORM.transaction(ACTOR) as tx:\n"
    << "            tx.execute(\"select 1\")\n"
    << "        checks[\"store\"] = \"ok\"\n"
    << "    except Exception as e:  # noqa: BLE001 (reported, not raised: a probe answers)\n"
    << "        checks[\"store\"] = type(e).__name__\n"
    << "    for system, env in DEPENDENCIES.items():\n"
    << "        url = urllib.parse.urlparse(os.environ.get(env, \"\"))\n"
    << "        if not url.hostname:\n"
    << "            checks[system] = \"not configured (\" + env + \")\"\n"
    << "            continue\n"
    << "        try:\n"
    << "            socket.create_connection((url.hostname, url.port or (443 if url.scheme == \"https\" else 80)), timeout=2).close()\n"
    << "            checks[system] = \"ok\"\n"
    << "        except OSError as e:\n"
    << "            checks[system] = type(e).__name__\n"
    << "    return all(v == \"ok\" for v in checks.values()), checks\n"
    << "\n"
    << "\n"
    << "def metrics_text():\n"
    << "    lines = []\n"
    << "    with METRICS_LOCK:\n"
    << "        for name, help_text, metric in ((\"optum_cases_total\", \"cases by outcome\", \"cases\"),\n"
    << "                                        (\"optum_calls_total\", \"calls to kept systems\", \"calls\"),\n"
    << "                                        (\"optum_call_errors_total\", \"failed calls to kept systems\", \"errors\"),\n"
    << "                                        (\"optum_call_seconds_total\", \"time spent in calls to kept systems\", \"seconds\")):\n"
    << "            lines += [f\"# HELP {name} {help_text}\", f\"# TYPE {name} counter\"]\n"
    << "            label = \"outcome\" if metric == \"cases\" else \"operation\"\n"
    << "            for key, value in sorted(METRICS[metric].items()):\n"
    << "                lines.append(f'{name}{{service=\"{SERVICE}\",{label}=\"{key}\"}} {round(value, 6)}')\n"
    << "    return \"\\n\".join(lines) + \"\\n\"\n"
    << "\n"
    << "\n"
    << "class Hooks(http.server.BaseHTTPRequestHandler):\n"
    << "    \"\"\"GET /health (alive), /ready (each dependency checked), /metrics (Prometheus text).\"\"\"\n"
    << "\n"
    << "    def answer(self, status, body=None, content_type=\"application/json\"):\n"
    << "        self.send_response(status)\n"
    << "        if body is not None:\n"
    << "            data = body.encode() if isinstance(body, str) else json.dumps(body).encode()\n"
    << "            self.send_header(\"content-type\", content_type)\n"
    << "            self.send_header(\"content-length\", str(len(data)))\n"
    << "            self.end_headers()\n"
    << "            self.wfile.write(data)\n"
    << "        else:\n"
    << "            self.end_headers()\n"
    << "\n"
    << "    def do_GET(self):\n"
    << "        if self.path == \"/health\":\n"
    << "            return self.answer(200, {\"status\": \"ok\", \"service\": SERVICE})\n"
    << "        if self.path == \"/ready\":\n"
    << "            ok, checks = readiness()\n"
    << "            return self.answer(200 if ok else 503, {\"ready\": ok, \"checks\": checks})\n"
    << "        if self.path == \"/metrics\":\n"
    << "            return self.answer(200, metrics_text(), \"text/plain; version=0.0.4\")\n"
    << "        security_event(\"unknown_path\", method=\"GET\", path=self.path[:100], peer=self.client_address[0])\n"
    << "        return self.answer(404)\n"
    << "\n"
    << "    def log_message(self, *args):\n"
    << "        pass\n"
    << "\n"
    << "\n"
     ;
  return py.str();
}

std::string hooks_js() {
  std::ostringstream js;
  js
    << "// --- the hooks (docs/plans/services-for-teams.md, \"Hooks and monitors\"): health, metrics, logs and\n"
    << "// security events, for the tools IT and security already run. What is done with them is the customer's.\n"
    << "const METRICS = { cases: {}, calls: {}, errors: {}, seconds: {} };\n"
    << "\n"
    << "// One JSON line on stderr: ids, steps and timings, never a value from a record.\n"
    << "function logEvent(kind, fields = {}) {\n"
    << "  process.stderr.write(JSON.stringify({ at: Math.round(Date.now()) / 1000, service: SERVICE, kind, ...fields }) + \"\\n\");\n"
    << "}\n"
    << "function securityEvent(event, fields = {}) {\n"
    << "  logEvent(\"security\", { event, ...fields });\n"
    << "}\n"
    << "function count(metric, key, by = 1) {\n"
    << "  METRICS[metric][key] = (METRICS[metric][key] || 0) + by;\n"
    << "}\n"
    << "\n"
    << "// A kept system's client, counted and timed per system and operation.\n"
    << "function instrumented(system, call) {\n"
    << "  return async function (...args) {\n"
    << "    const op = system + \" \" + (args.length ? String(args[0]).slice(0, 40) : \"\");\n"
    << "    const start = process.hrtime.bigint();\n"
    << "    try {\n"
    << "      return await call(...args);\n"
    << "    } catch (e) {\n"
    << "      count(\"errors\", op);\n"
    << "      logEvent(\"call_failed\", { system, operation: op, error: e && e.name });\n"
    << "      throw e;\n"
    << "    } finally {\n"
    << "      count(\"calls\", op);\n"
    << "      count(\"seconds\", op, Number(process.hrtime.bigint() - start) / 1e9);\n"
    << "    }\n"
    << "  };\n"
    << "}\n"
    << "\n"
    << "function reachable(url) {\n"
    << "  return new Promise((resolve) => {\n"
    << "    let u;\n"
    << "    try {\n"
    << "      u = new URL(url);\n"
    << "    } catch (e) {\n"
    << "      resolve(\"not configured\");\n"
    << "      return;\n"
    << "    }\n"
    << "    const s = net.connect({ host: u.hostname, port: Number(u.port) || (u.protocol === \"https:\" ? 443 : 80), timeout: 2000 });\n"
    << "    s.on(\"connect\", () => { s.destroy(); resolve(\"ok\"); });\n"
    << "    s.on(\"timeout\", () => { s.destroy(); resolve(\"timeout\"); });\n"
    << "    s.on(\"error\", (e) => resolve(e.code || \"error\"));\n"
    << "  });\n"
    << "}\n"
    << "\n"
    << "// Each dependency checked: the platform's store, and each kept system's address reachable.\n"
    << "async function readiness() {\n"
    << "  const checks = {};\n"
    << "  try {\n"
    << "    await platform().transaction(ACTOR, (tx) => tx.execute(\"select 1\"));\n"
    << "    checks.store = \"ok\";\n"
    << "  } catch (e) {\n"
    << "    checks.store = (e && e.name) || \"error\";\n"
    << "  }\n"
    << "  for (const [system, url] of Object.entries(DEPENDENCIES)) checks[system] = url ? await reachable(url) : \"not configured\";\n"
    << "  return { ready: Object.values(checks).every((v) => v === \"ok\"), checks };\n"
    << "}\n"
    << "\n"
    << "function metricsText() {\n"
    << "  const lines = [];\n"
    << "  for (const [name, help, metric] of [[\"optum_cases_total\", \"cases by outcome\", \"cases\"], [\"optum_calls_total\", \"calls to kept systems\", \"calls\"],\n"
    << "    [\"optum_call_errors_total\", \"failed calls to kept systems\", \"errors\"], [\"optum_call_seconds_total\", \"time spent in calls to kept systems\", \"seconds\"]]) {\n"
    << "    lines.push(`# HELP ${name} ${help}`, `# TYPE ${name} counter`);\n"
    << "    const label = metric === \"cases\" ? \"outcome\" : \"operation\";\n"
    << "    for (const key of Object.keys(METRICS[metric]).sort()) lines.push(`${name}{service=\"${SERVICE}\",${label}=\"${key}\"} ${Math.round(METRICS[metric][key] * 1e6) / 1e6}`);\n"
    << "  }\n"
    << "  return lines.join(\"\\n\") + \"\\n\";\n"
    << "}\n"
    << "\n"
    << "// GET /health (alive), /ready (each dependency checked), /metrics (Prometheus text); null: not a hook.\n"
    << "async function hook(req, res) {\n"
    << "  if (req.method !== \"GET\") return false;\n"
    << "  if (req.url === \"/health\") {\n"
    << "    res.writeHead(200, { \"content-type\": \"application/json\" }).end(JSON.stringify({ status: \"ok\", service: SERVICE }));\n"
    << "  } else if (req.url === \"/ready\") {\n"
    << "    const r = await readiness();\n"
    << "    res.writeHead(r.ready ? 200 : 503, { \"content-type\": \"application/json\" }).end(JSON.stringify(r));\n"
    << "  } else if (req.url === \"/metrics\") {\n"
    << "    res.writeHead(200, { \"content-type\": \"text/plain; version=0.0.4\" }).end(metricsText());\n"
    << "  } else {\n"
    << "    securityEvent(\"unknown_path\", { method: \"GET\", path: String(req.url).slice(0, 100), peer: req.socket.remoteAddress });\n"
    << "    res.writeHead(404).end();\n"
    << "  }\n"
    << "  return true;\n"
    << "}\n"
    << "\n"
     ;
  return js.str();
}

namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;
namespace fs = std::filesystem;

// ------------------------------------------------------------------------------------ paths

struct Tok {
  enum Kind { Key, Index, Star } kind;
  std::string key;
  long index = 0;
};

std::vector<Tok> tokens(const std::string& path) {
  std::vector<Tok> out;
  std::string cur;
  auto flush = [&] {
    if (!cur.empty()) out.push_back({Tok::Key, cur, 0});
    cur.clear();
  };
  for (std::size_t i = 0; i < path.size(); ++i) {
    const char c = path[i];
    if (c == '.') {
      flush();
    } else if (c == '[') {
      flush();
      const auto close = path.find(']', i);
      const std::string inner = path.substr(i + 1, close - i - 1);
      if (inner == "*") out.push_back({Tok::Star, "", 0});
      else out.push_back({Tok::Index, "", std::stol(inner)});
      i = close;
    } else {
      cur += c;
    }
  }
  flush();
  return out;
}

std::string py_literal(const json& v) {
  if (v.is_null()) return "None";
  if (v.is_boolean()) return v.get<bool>() ? "True" : "False";
  if (v.is_array()) {
    std::string s = "[";
    for (std::size_t i = 0; i < v.size(); ++i) s += (i ? ", " : "") + py_literal(v[i]);
    return s + "]";
  }
  if (v.is_object()) {
    std::string s = "{";
    bool first = true;
    for (const auto& [k, x] : v.items()) {
      s += (first ? "" : ", ") + json(k).dump() + ": " + py_literal(x);
      first = false;
    }
    return s + "}";
  }
  return v.dump();  // strings and numbers: JSON's spelling is Python's
}

// A source path ("order.billing.email", "step2.result[0]", "order.line_items[*].name") as Python.
// `iter_prefix`: inside a list comprehension over that list, its element is `it`.
std::string py_access(const std::string& path, const std::string& singular, const std::string& iter_prefix) {
  std::string base = path;
  std::string var;
  if (!iter_prefix.empty() && path.starts_with(iter_prefix + "[*]")) {
    var = "it";
    base = path.substr(iter_prefix.size() + 3);
  }
  auto toks = tokens(base);
  std::size_t i = 0;
  if (var.empty()) {
    if (toks.empty()) throw IrError("generate: empty source path");
    if (toks[0].kind == Tok::Key && toks[0].key == singular) {
      var = singular;
      i = 1;
    } else if (toks[0].kind == Tok::Key && toks[0].key == "event") {
      var = "event";  // the event that triggered the work
      i = 1;
    } else if (toks[0].kind == Tok::Key && toks[0].key.starts_with("step") && toks.size() >= 2 && toks[1].key == "result") {
      var = "r" + toks[0].key.substr(4);
      i = 2;
    } else {
      throw IrError("generate: can't express the source " + path);
    }
  }
  std::string s = var;
  for (; i < toks.size(); ++i) {
    if (toks[i].kind == Tok::Key) s += "[" + json(toks[i].key).dump() + "]";
    else if (toks[i].kind == Tok::Index) s += "[" + std::to_string(toks[i].index) + "]";
    else throw IrError("generate: a list in " + path + " outside a loop over it");
  }
  return s;
}

// The structure a step sends, rebuilt from its fields' paths.
struct Shape {
  std::string leaf;  // a Python expression, for a value
  std::vector<std::pair<std::string, std::unique_ptr<Shape>>> keys;
  std::map<long, std::unique_ptr<Shape>> items;
  std::unique_ptr<Shape> star;   // the same element for every item of a list
  std::string star_over;        // the source list the star iterates over
  bool is_list() const { return !items.empty() || star; }
};

Shape* child(Shape& n, const Tok& t) {
  if (t.kind == Tok::Key) {
    for (auto& [k, c] : n.keys) {
      if (k == t.key) return c.get();
    }
    n.keys.emplace_back(t.key, std::make_unique<Shape>());
    return n.keys.back().second.get();
  }
  if (t.kind == Tok::Index) {
    auto& c = n.items[t.index];
    if (!c) c = std::make_unique<Shape>();
    return c.get();
  }
  if (!n.star) n.star = std::make_unique<Shape>();
  return n.star.get();
}

std::string emit(const Shape& n) {
  if (!n.leaf.empty()) return n.leaf;
  if (n.star) return "[" + emit(*n.star) + " for it in " + n.star_over + "]";
  if (!n.items.empty()) {
    std::string s = "[";
    bool first = true;
    for (const auto& [i, c] : n.items) {
      s += (first ? "" : ", ") + emit(*c);
      first = false;
    }
    return s + "]";
  }
  std::string s = "{";
  bool first = true;
  for (const auto& [k, c] : n.keys) {
    s += (first ? "" : ", ") + json(k).dump() + ": " + emit(*c);
    first = false;
  }
  return s + "}";
}

std::string upper(std::string s) {
  for (auto& c : s) c = std::isalnum(static_cast<unsigned char>(c)) ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : '_';
  return s;
}

std::string event_access(const std::string& dotted) {
  std::string s = "event";
  std::stringstream ss(dotted);
  for (std::string part; std::getline(ss, part, '.');) s += "[" + json(part).dump() + "]";
  return s;
}

// A value an answer gives: {"copy": path} or {"join": [paths], "sep": " "} or {"constant": v}.
std::string answer_value(const json& v, const std::string& singular) {
  if (v.contains("copy")) return py_access(v["copy"].get<std::string>(), singular, "");
  if (v.contains("join")) {
    std::string parts;
    for (const auto& p : v["join"]) parts += (parts.empty() ? "" : ", ") + py_access(p.get<std::string>(), singular, "");
    return json(v.value("sep", " ")).dump() + ".join(str(x) for x in [" + parts + "] if x)";
  }
  if (v.contains("constant")) return py_literal(v["constant"]);
  throw IrError("generate: an answer's value must be copy, join or constant: " + v.dump());
}

std::string sha16(const std::string& s) { return sha256_hex(s).substr(0, 16); }

double secs(const std::string& t) {
  int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
  if (std::sscanf(t.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6) return 0;
  y -= mo <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const int yoe = y - era * 400;
  const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (static_cast<double>(era) * 146097 + doe - 719468) * 86400.0 + h * 3600.0 + mi * 60.0 + s;
}

// Two people approved this plan (by hash), unexpired, in an intact audit log. Not used up: the same
// approved plan may be generated again (it gives the same files).
std::vector<std::string> approved_by(const fs::path& log, const std::string& subject, bool accept_test_bench,
                                     bool& by_test_bench, bool any_time = false) {
  by_test_bench = false;
  const bool test_log = audit_is_test_bench(log);
  const AuditCheck c = audit_verify(log);
  if (!c.ok) throw IrError("generate: the audit log is broken (" + c.problem + ")");
  const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tm{};
  gmtime_r(&t, &tm);
  char now[32];
  std::strftime(now, sizeof now, "%Y-%m-%dT%H:%M:%SZ", &tm);
  std::ifstream in(log);
  std::vector<std::string> best;
  for (std::string line; std::getline(in, line);) {
    const json e = json::parse(line);
    if (e.value("action", "") != "approve" || e.value("subject", "") != subject) continue;
    if (!any_time && secs(e["detail"].value("expires_at", "")) < secs(now)) continue;
    const bool test = e["detail"].value("test_bench", false);
    if (test && !(accept_test_bench && test_log)) continue;  // the test bench's approver counts only on the test bench
    std::vector<std::string> who = e["detail"]["approvers"].get<std::vector<std::string>>();
    if (who.size() > best.size()) best = who, by_test_bench = test;
  }
  return best;
}

}  // namespace

std::string plan_hash(const ojson& plan) { return sha16(plan.dump()); }


// ------------------------------------------------------------------------------------ JavaScript
//
// The same plan and answers as a Node service (a second language, the audit's #3): REST and GraphQL
// systems, an event trigger, preconditions, copied, templated and constant fields, per-item loops,
// and branches on a read's result or a value in it, on the platform's JavaScript port
// (Core/platform/js). What it can't write yet, it refuses by name: never a service that does less.

std::string js_literal(const json& v) { return v.dump(); }

// A plan's Python-style expression for the same value, in JavaScript: the paths py_access writes
// (x["a"][0]) are already both; str() is String().
std::string emit_js(const Shape& n) {
  if (!n.leaf.empty()) return n.leaf;
  if (n.star) return "(" + n.star_over + ").map((it) => (" + emit_js(*n.star) + "))";
  if (!n.items.empty()) {
    std::string s = "[";
    bool first = true;
    for (const auto& [i, c] : n.items) {
      s += (first ? "" : ", ") + emit_js(*c);
      first = false;
    }
    return s + "]";
  }
  std::string s = "{";
  bool first = true;
  for (const auto& [k, c] : n.keys) {
    s += (first ? "" : ", ") + json(k).dump() + ": " + emit_js(*c);
    first = false;
  }
  return s + "}";
}

ojson generate_js(const GenerateInputs& in, const std::vector<std::string>& who, bool by_test_bench, std::map<std::string, ojson>& entries) {
  const ojson& plan = in.plan;
  const json& ans = in.answers;
  const json& answers = ans["answers"];
  const std::string target = plan["target"].get<std::string>(), hash = plan_hash(plan), subject = "plan:" + target + "/" + hash;
  auto refuse = [&](const std::string& what) {
    throw IrError("generate --language js: " + what + " isn't in the JavaScript generator yet; generate this plan in Python");
  };
  if (answers.contains("trigger") && answers["trigger"].contains("poll")) refuse("a polling trigger");
  for (const auto& [about, an] : answers.items())
    if (an.is_object() && (an.contains("lookup") || an.contains("when_not_found"))) refuse("an answer that looks a value up (\"" + about + "\")");
  const std::string case_name = plan["case"].get<std::string>();
  const std::string case_resource = case_name.substr(case_name.find(' ') + 1);
  std::string singular = case_resource;
  if (singular.size() > 1 && singular.back() == 's') singular.pop_back();
  // A write one per case by a natural key, checked by an earlier read (the Python generator's guard).
  for (const auto& st : plan["steps"]) {
    if (st["access"] != "write") continue;
    for (const auto& f : st["fields"])
      if (f["source"]["kind"] == "template" && f["source"]["from"] == singular + ".id")
        for (const auto& r : plan["steps"])
          if (r["n"] < st["n"] && r["access"] == "read" && r["system"] == st["system"]) refuse("a write guarded by an earlier read of the same key");
  }
  const json& systems = ans["systems"];
  std::set<std::string> used;
  std::ostringstream js;
  js << "// GENERATED by `optum generate --language js`: do not edit. Change the plan or its answers, have them approved,\n"
     << "// and generate again (the same plan, answers and store give this same file).\n//\n"
     << "// Replaces: " << target << "\n"
     << "// Plan: " << hash << " (" << plan["cases"].dump() << " " << case_resource << " of evidence), approved by " << who[0] << " and " << who[1]
     << " (audit: " << subject << ")\n"
     << (by_test_bench ? "// !! TEST BENCH: approved by the test bench's automated approver, not by people. For the test company\n"
                         "// !! only: never run this for a real company; a real plan needs two people's approval.\n" : "")
     << "// Answers: " << sha16(ans.dump()) << "\n"
     << "// Every step below names its plan step and where each value comes from, with its support.\n"
     << "\"use strict\";\n"
     << "const http = require(\"node:http\");\n"
     << "const net = require(\"node:net\");\n"
     << "const path = require(\"node:path\");\n"
     << "const { ClaimLost, Platform } = require(process.env.OPTUM_PLATFORM_JS || \"/platform/optum_platform.js\");  // transactions, idempotency, audit\n\n";
  for (const auto& [sys, cfg] : systems.items()) {
    const std::string kind = cfg["kind"].get<std::string>();
    const std::string entry = kind == "rest" ? "rest_json" : kind == "graphql" ? "graphql_json" : "";
    if (entry.empty()) refuse("a system of kind " + kind);
    if (!entries.count(entry)) throw IrError("generate: the store has no JavaScript " + entry);
    if (used.insert(entry).second) {
      std::ifstream f(fs::path(entries[entry]["path"].get<std::string>()) / "code.js");
      std::stringstream ss;
      ss << f.rdbuf();
      js << "// --- from the function store: " << entry << " (" << entries[entry]["origin"].get<std::string>() << ", JavaScript)\n" << ss.str() << "\n";
    }
  }
  js << "// The clients, through one object (a test or a drill can stand in for them).\nconst clients = {";
  for (const auto& e : used) js << " " << e << ",";
  js << " };\n\n"
     << "// --- configuration: from the environment (secrets never in code)\n"
     << "const SERVICE = " << json(ans.value("service", "generated")).dump() << ";\n"
     << "const ACTOR = " << json("generated:" + target).dump() << ";\n"
     << "const SHADOW = (process.env.MODE || \"shadow\") === \"shadow\";  // shadow: compute everything, write nothing (drafts)\n";
  for (const auto& [sys, cfg] : systems.items()) {
    const std::string U = upper(sys);
    js << "const " << U << "_URL = process.env[" << json(cfg["url_env"].get<std::string>()).dump() << "] || " << json(cfg.value("url_default", "")).dump() << ";\n";
  }
  for (const auto& [sys, cfg] : systems.items()) {
    const std::string U = upper(sys);
    const bool gql = cfg["kind"] == "graphql";
    js << "\nasync function call_" << sys << "(method, path, body = null, params = null, headers = null) {\n";
    std::string auth = "null";
    if (cfg.contains("auth_env")) {
      js << "  const auth = [process.env[" << json(cfg["auth_env"][0].get<std::string>()).dump() << "], process.env["
         << json(cfg["auth_env"][1].get<std::string>()).dump() << "]];\n";
      auth = "auth";
    }
    if (cfg.contains("headers_env")) {
      js << "  headers = { ...(headers || {}) };\n";
      for (const auto& [h, v] : cfg["headers_env"].items()) {
        const std::string env = v.is_string() ? v.get<std::string>() : v["env"].get<std::string>();
        const std::string prefix = v.is_object() ? v.value("prefix", "") : "";
        js << "  headers[" << json(h).dump() << "] = " << (prefix.empty() ? "" : json(prefix).dump() + " + ") << "process.env[" << json(env).dump() << "];\n";
      }
    }
    if (gql) js << "  return clients.graphql_json(" << U << "_URL + path, body, { auth: " << auth << ", headers });\n}\n";
    else js << "  return clients.rest_json(method, " << U << "_URL + path, { auth: " << auth << ", body, params, headers });\n}\n";
  }
  js << "\n// The platform (Postgres through pg), made at first use; use() puts another in its place (tests, drills).\n"
     << "let PLATFORM = null;\n"
     << "function platform() {\n"
     << "  if (!PLATFORM) PLATFORM = new Platform(new (require(\"pg\").Pool)({ connectionString: process.env.SERVICE_DSN }), { service: SERVICE });\n"
     << "  return PLATFORM;\n}\n"
     << "function use(p) {\n  PLATFORM = p;\n}\n\n"
     << "class NotReady extends Error {}  // the case isn't in the state the work starts from yet: the sender should retry\n\n"
     << "// A write to a kept system; in shadow mode recorded as a draft instead (its result stands in for the real one).\n"
     << "async function write(caseId, step, label, payload, call) {\n"
     << "  if (SHADOW) {\n    await platform().draft(ACTOR, caseId, step, label, payload);\n    return `draft:${caseId}:${step}`;\n  }\n"
     << "  return call();\n}\n\n";
  {
    std::string deps;
    for (const auto& [sys, cfg] : systems.items()) deps += (deps.empty() ? "" : ", ") + json(sys).dump() + ": " + upper(sys) + "_URL";
    js << "const DEPENDENCIES = { " << deps << " };  // the kept systems the plan calls, by address\n\n" << hooks_js();
    for (const auto& [sys, cfg] : systems.items()) js << "call_" << sys << " = instrumented(" << json(sys).dump() << ", call_" << sys << ");\n";
    js << "\n";
  }
  js << "// A value in a read's answer, or null where the answer doesn't hold it.\n"
     << "function valueAt(get) {\n  try {\n    const v = get();\n    return v === undefined ? null : v;\n  } catch (e) {\n    return null;\n  }\n}\n\n"
     << "// Whether a read found anything (the plan's rule, as the Python service's found()).\n"
     << "function found(result) {\n"
     << "  if (result && typeof result === \"object\" && !Array.isArray(result)) {\n"
     << "    for (const k of [\"total\", \"count\"]) if (typeof result[k] === \"number\") return result[k] > 0;\n"
     << "    for (const k of [\"list\", \"records\", \"data\", \"items\", \"results\"]) if (Array.isArray(result[k])) return result[k].length > 0;\n"
     << "    return Object.keys(result).length > 0;\n  }\n"
     << "  return Array.isArray(result) ? result.length > 0 : Boolean(result);\n}\n\n"
     << "// A copy trimmed and lower-cased, as the plan saw the old component send it.\n"
     << "function norm_text(value) {\n  return value === null || value === undefined ? \"\" : String(value).trim().toLowerCase();\n}\n\n"
     << "// Query parameters from their nested form ({where: [{value: x}]}) to bracketed keys (where[0][value]=x).\n"
     << "function bracket_query(params, prefix = \"\") {\n  const out = {};\n"
     << "  for (const [k, v] of Object.entries(params)) {\n    const key = prefix ? `${prefix}[${k}]` : String(k);\n"
     << "    if (v && typeof v === \"object\") Object.assign(out, bracket_query(v, key));\n    else out[key] = v;\n  }\n  return out;\n}\n\n";

  // The work for one case.
  const json& case_read = ans["case_read"];
  js << "async function run(case_id, event) {\n";
  for (const auto& st : plan["steps"]) js << "  let r" << st["n"].get<long>() << " = null;\n";
  js << "  // The " << singular << ", read by id (answers: case_read: " << case_read.value("why", "") << ")\n"
     << "  const " << singular << " = await call_" << case_read["system"].get<std::string>() << "(\"GET\", "
     << json(case_read["path"].get<std::string>().substr(0, case_read["path"].get<std::string>().find("{}"))).dump() << " + String(case_id));\n";
  for (const auto& pc : plan["preconditions"]) {
    const std::string field = pc["field"].get<std::string>();
    const std::string now = py_access(field, singular, "");
    const std::string want = js_literal(pc["value"]);
    js << "  // Precondition (plan): " << field << " is " << json(pc["value"]).dump() << " when the work starts (" << pc["support"].get<std::string>() << ")\n"
       << "  const lifecycle = " << plan.value("lifecycle", ojson::array()).dump() << ";\n"
       << "  if (" << now << " !== " << want << ") {\n"
       << "    if (lifecycle.includes(" << now << ") && lifecycle.includes(" << want << ") && lifecycle.indexOf(" << now << ") > lifecycle.indexOf(" << want << "))\n"
       << "      return { case: String(case_id), skipped: " << json("already past " + pc["value"].get<std::string>() + ": ").dump() << " + String(" << now << ") };\n"
       << "    throw new NotReady(" << json(field + " is not " + pc["value"].get<std::string>() + " yet").dump() << ");\n  }\n";
  }
  long open_only_if = 0;
  std::string ind = "  ";
  for (const auto& st : plan["steps"]) {
    const long n = st["n"].get<long>();
    const std::string label = st["label"].get<std::string>(), op = st["operation"].get<std::string>(), sys = st["system"].get<std::string>();
    if (op.starts_with("rpc ") || op.find(" (SOAP ") != std::string::npos) refuse("a step on a " + std::string(op.starts_with("rpc ") ? "JSON-RPC" : "SOAP") + " system");
    const long only_if = st.contains("only_if") ? st["only_if"]["step"].get<long>() : 0;
    if (only_if != open_only_if) {
      if (open_only_if) {
        ind = "  ";
        js << ind << "}\n";
      }
      if (only_if) {
        if (st["only_if"].contains("field")) {
          const std::string field = st["only_if"]["field"].get<std::string>();
          js << ind << "// Only if step " << only_if << " answered " << field << " = " << st["only_if"]["equals"].dump() << " (plan: "
             << st["only_if"]["support"].get<std::string>() << ")\n"
             << ind << "if (valueAt(() => " << py_access("step" + std::to_string(only_if) + ".result." + field, singular, "") << ") === "
             << js_literal(st["only_if"]["equals"]) << ") {\n";
        } else {
          js << ind << "// Only if step " << only_if << " found nothing (plan: " << st["only_if"]["support"].get<std::string>() << ")\n"
             << ind << "if (!found(r" << only_if << ")) {\n";
        }
        ind = "    ";
      }
      open_only_if = only_if;
    }
    js << ind << "// Step " << n << ": " << label << " (" << op << ", " << st["access"].get<std::string>() << ")\n";
    const bool loop = st.contains("for_each");
    std::string body_ind = ind;
    if (loop) {
      const std::string over = st["for_each"]["over"].get<std::string>();
      js << ind << "//   once per item of " << over << " (plan: " << st["for_each"]["support"].get<std::string>() << ")\n"
         << ind << "r" << n << " = [];\n" << ind << "for (const it of " << py_access(over, singular, "") << ") {\n";
      body_ind = ind + "  ";
    }
    Shape root;
    for (const auto& f : st["fields"]) {
      const std::string fpath = f["path"].get<std::string>();
      const auto& src = f["source"];
      const std::string kind = src["kind"].get<std::string>();
      const auto toks = tokens(fpath);
      std::string iter, expr, why;
      if (kind == "copy" || kind == "lookup") {
        const std::string from = src["from"].get<std::string>();
        if (from.find("[*]") != std::string::npos) iter = from.substr(0, from.find("[*]"));
        expr = py_access(from, singular, iter);
        why = kind + " of " + from;
        if (src.contains("normalised")) expr = "norm_text(" + expr + ")", why += ", " + src["normalised"].get<std::string>();
      } else if (kind == "template") {
        const std::string text = src["text"].get<std::string>();
        const std::string pre = text.substr(0, text.find('{')), suf = text.substr(text.find('}') + 1);
        expr = (pre.empty() ? "" : json(pre).dump() + " + ") + "String(" + py_access(src["from"].get<std::string>(), singular, "") + ")" +
               (suf.empty() ? "" : " + " + json(suf).dump());
        why = "pattern " + text;
      } else if (kind == "constant") {
        expr = js_literal(src["value"]);
        why = "constant";
      } else {
        throw IrError("generate: " + op + " → " + fpath + " has no source (" + kind + ") and no answer");
      }
      js << body_ind << "//   " << fpath << " <- " << why << " (" << f["support"].get<std::string>() << ")\n";
      Shape* cur = &root;
      for (const auto& t : toks) {
        if (t.kind == Tok::Star && cur->star_over.empty() && !iter.empty()) cur->star_over = py_access(iter, singular, "");
        cur = child(*cur, t);
      }
      cur->leaf = expr;
    }
    const std::string method = op.substr(0, op.find(' '));
    const std::string upath = op.substr(op.find(' ') + 1);
    std::string body = "null", query, headers;
    std::map<std::string, std::string> parts;
    for (auto& [k, c] : root.keys) {
      if (k == "body") body = emit_js(*c);
      if (k == "query") query = emit_js(*c);
      if (k == "headers") headers = emit_js(*c);
      if (k == "path")
        for (auto& [k2, c2] : c->keys) parts[k2] = emit_js(*c2);
    }
    std::vector<std::string> pieces;
    for (std::size_t from = 0;;) {
      const auto at = upath.find("{}", from);
      pieces.push_back(upath.substr(from, at == std::string::npos ? std::string::npos : at - from));
      if (at == std::string::npos) break;
      from = at + 2;
    }
    std::string url = pieces[0].empty() && pieces.size() > 1 ? "" : json(pieces[0]).dump();
    for (std::size_t i = 1; i < pieces.size(); ++i) {
      const std::string name = i + 1 == pieces.size() && pieces[i].empty() ? "id" : "p" + std::to_string(i);
      if (!parts.count(name)) throw IrError("generate: " + label + ": nothing in the plan fills the path's {} (path." + name + ")");
      url += (url.empty() ? "" : " + ") + std::string("String(") + parts[name] + ")" + (pieces[i].empty() ? "" : " + " + json(pieces[i]).dump());
    }
    const std::string ns = std::to_string(n);
    js << body_ind << "const p" << ns << " = " << body << ";\n";
    if (!query.empty()) js << body_ind << "const q" << ns << " = " << query << ";\n";
    if (!headers.empty()) js << body_ind << "const h" << ns << " = " << headers << ";\n";
    const std::string call = "call_" + sys + "(" + json(method).dump() + ", " + url + ", p" + ns + ", " + (query.empty() ? "null" : "bracket_query(q" + ns + ")") +
                             ", " + (headers.empty() ? "null" : "h" + ns) + ")";
    const std::string value = st["access"] == "write" ? "await write(case_id, " + ns + ", " + json(label).dump() + ", p" + ns + ", () => " + call + ")" : "await " + call;
    if (loop) js << body_ind << "r" << ns << ".push(" << value << ");\n" << ind << "}\n";
    else js << body_ind << "r" << ns << " = " << value << ";\n";
  }
  if (open_only_if) js << "  }\n";
  js << "  return { case: String(case_id), shadow: SHADOW };\n}\n\n";

  // The trigger: an event, posted to the service.
  if (!answers.contains("trigger") || !answers["trigger"].contains("event")) refuse("a plan whose trigger isn't an event");
  const json& ev = answers["trigger"]["event"];
  auto event_js = [](const std::string& dotted) {
    std::string s = "event";
    std::stringstream ss(dotted);
    for (std::string part; std::getline(ss, part, '.');) s += "[" + json(part).dump() + "]";
    return s;
  };
  js << "// The trigger (answers: " << answers["trigger"].value("why", "") << "): each event's work is done once (claimed by its key).\n"
     << "async function handle(event) {\n"
     << "  if (!event || typeof event !== \"object\" || event.type !== " << json(ev["type"].get<std::string>()).dump() << ") {\n    count(\"cases\", \"ignored\");\n    return 200;\n  }\n"
     << "  const case_id = " << event_js(ev["case_id"].get<std::string>()) << ";\n"
     << "  const claim = await platform().claim(\"event \" + String(" << event_js(ev["key"].get<std::string>()) << "), ACTOR);\n"
     << "  if (claim.done) {\n    count(\"cases\", \"duplicate\");\n    return 200;\n  }\n"
     << "  if (claim.busy) {\n    count(\"cases\", \"busy\");\n    return 409;\n  }\n"
     << "  const start = Date.now();\n"
     << "  let result;\n  try {\n    result = await run(case_id, event);\n  } catch (e) {\n"
     << "    await claim.release(e instanceof NotReady ? `not ready: ${e.message}` : `${e.name}: ${e.message}`);\n"
     << "    count(\"cases\", e instanceof NotReady ? \"not_ready\" : \"failed\");\n"
     << "    if (!(e instanceof NotReady)) logEvent(\"case_failed\", { case: String(case_id), error: e && e.name });\n"
     << "    return e instanceof NotReady ? 409 : 500;  // released, so the sender's retry can do it; the audit keeps why\n  }\n"
     << "  try {  // the case's record lands with the finish, or neither does (the claim was taken over)\n"
     << "    await claim.finish(result, (tx) => tx.audit(\"case_handled\", " << json(singular + " ").dump() << " + String(case_id), null, result));\n"
     << "  } catch (e) {\n    if (!(e instanceof ClaimLost)) throw e;\n    count(\"cases\", \"claim_lost\");\n"
     << "    logEvent(\"claim_lost\", { case: String(case_id) });\n    return 409;\n  }\n"
     << "  count(\"cases\", \"handled\");\n"
     << "  logEvent(\"case_handled\", { case: String(case_id), seconds: (Date.now() - start) / 1000 });\n"
     << "  return 200;\n}\n\n"
     << "const MAX_EVENT_BYTES = parseInt(process.env.MAX_EVENT_BYTES || \"1048576\", 10);  // a bigger body is refused before it's read\n"
     << "const server = http.createServer(async (req, res) => {\n"
     << "  if (await hook(req, res)) return;\n"
     << "  if (req.method !== \"POST\" || req.url !== " << json(ev["path"].get<std::string>()).dump() << ") {\n"
     << "    securityEvent(\"unknown_path\", { method: req.method, path: String(req.url).slice(0, 100), peer: req.socket.remoteAddress });\n"
     << "    res.writeHead(404).end();\n    return;\n  }\n"
     << "  if (parseInt(req.headers[\"content-length\"] || \"0\", 10) > MAX_EVENT_BYTES) {\n"
     << "    securityEvent(\"oversized_event\", { bytes: parseInt(req.headers[\"content-length\"], 10), peer: req.socket.remoteAddress });\n"
     << "    res.writeHead(413, { connection: \"close\" }).end();\n    req.destroy();\n    return;\n  }\n"
     << "  const chunks = [];\n  let size = 0;\n"
     << "  req.on(\"data\", (c) => {\n    size += c.length;\n"
     << "    if (size > MAX_EVENT_BYTES) {  // no length said, or a false one: stopped at the limit\n"
     << "      securityEvent(\"oversized_event\", { bytes: size, peer: req.socket.remoteAddress });\n"
     << "      res.writeHead(413, { connection: \"close\" }).end();\n      req.destroy();\n    } else chunks.push(c);\n  });\n"
     << "  req.on(\"end\", () => {\n"
     << "    if (size > MAX_EVENT_BYTES) return;\n"
     << "    let event;\n    try {\n      event = JSON.parse(Buffer.concat(chunks).toString(\"utf8\"));\n    } catch (e) {\n"
     << "      securityEvent(\"malformed_event\", { peer: req.socket.remoteAddress });\n      res.writeHead(400).end();\n      return;\n    }\n"
     << "    handle(event).then((status) => res.writeHead(status).end(), () => res.writeHead(500).end());\n  });\n});\n\n"
     << "module.exports = { run, handle, clients, use, NotReady, server, metricsText, readiness };\n\n"
     << "if (require.main === module) {\n"
     << "  platform().migrate(path.join(__dirname, \"migrations\")).then(() => {\n"
     << "    const port = parseInt(process.env.PORT || \"7100\", 10);\n"
     << "    console.log(`${SERVICE} on :${port} (${SHADOW ? \"shadow\" : \"live\"}), generated from plan " << hash << "`);\n"
     << "    server.listen(port);\n  });\n}\n";

  fs::create_directories(in.out / "migrations");
  std::ofstream(in.out / "service.js") << js.str();
  std::ofstream(in.out / "migrations" / "0001_generated_drafts.up.sql")
      << "-- Writes a shadow run would have made, for comparison with the system it shadows.\n"
      << "create table generated_drafts (\n  id bigserial primary key,\n  case_id text not null,\n  step integer not null,\n"
      << "  operation text not null,\n  payload jsonb not null,\n  at timestamptz not null default now()\n);\n";
  std::ofstream(in.out / "migrations" / "0001_generated_drafts.down.sql") << "drop table generated_drafts;\n";
  std::ofstream(in.out / "plan.json") << plan.dump(1) << "\n";
  std::ofstream(in.out / "answers.json") << ans.dump(1) << "\n";
  ojson report = ojson::object();
  report["target"] = target;
  report["plan"] = hash;
  report["language"] = "js";
  report["approved_by"] = who;
  report["approved_on_test_bench"] = by_test_bench;
  report["answers"] = sha16(ans.dump());
  report["store_entries"] = std::vector<std::string>(used.begin(), used.end());
  report["steps"] = plan["steps"].size();
  report["files"] = {"service.js", "migrations/0001_generated_drafts.up.sql", "migrations/0001_generated_drafts.down.sql", "plan.json", "answers.json"};
  // The gate's security check, on what was just written: a finding stops here.
  {
    CheckServiceInputs ci;
    ci.dir = in.out;
    const auto sec = check_service(ci);
    report["security"] = {{"passed", sec["passed"]}, {"findings", sec["findings"].size()}, {"not_checked", sec["not_checked"]}};
    if (!sec["passed"].get<bool>())
      throw IrError("generate: the service fails the security check (optum check-service " + in.out.string() + "):\n" + check_service_markdown(sec));
  }
  return report;
}

ojson generate_service(const GenerateInputs& in) {
  const ojson& plan = in.plan;
  const json& ans = in.answers;
  const std::string target = plan["target"].get<std::string>();
  const std::string hash = plan_hash(plan);
  const std::string subject = "plan:" + target + "/" + hash;

  // 1. Two people approved this exact plan.
  bool by_test_bench = false;
  const auto who = approved_by(in.audit_log, subject, in.test_bench, by_test_bench, in.approval_any_time);
  if (who.size() < 2) {
    throw IrError("generate: plan " + hash + " for " + target + " needs two people's approval (has " +
                  std::to_string(who.size()) + "):\n  optum audit approve " + in.audit_log.string() + " --stage plan:" + target +
                  " --step " + hash + " --by NAME --by NAME");
  }
  // 2. Every question has an answer.
  std::vector<std::string> open;
  for (const auto& q : plan["questions"]) {
    if (!ans.contains("answers") || !ans["answers"].contains(q["about"].get<std::string>())) open.push_back(q["about"].get<std::string>());
  }
  if (!open.empty()) {
    std::string list;
    for (const auto& o : open) list += "\n  - " + o;
    throw IrError("generate: the plan's questions need answers first:" + list);
  }
  if (ans.value("target", "") != target) throw IrError("generate: the answers are for " + ans.value("target", "?") + ", not " + target);
  // A call the plan couldn't tie to a case, answered "part of the work", isn't in the plan's steps:
  // generating without it would leave that work undone. Plan again with the step held.
  for (const auto& [about, an] : ans["answers"].items())
    if (about.rfind("untied: ", 0) == 0 && an.value("decision", "").find("unrelated") == std::string::npos)
      throw IrError("generate: \"" + about.substr(8) + "\" is answered as part of the work, but the plan has no step for it: "
                    "plan the service again with that call tied to the case (optum plan-service), then generate");
  for (const auto& [about, an] : ans["answers"].items()) {
    if (about.rfind("path: ", 0) == 0 && !an.contains("decision")) {
      throw IrError("generate: the answer to \"" + about + "\" needs a decision (what the replacement does on that path)");
    }
  }

  // 3. The store entries the service is built from (in-house first).
  std::map<std::string, ojson> entries;
  for (const auto& store : in.stores) {
    for (const auto& e : store_list(store)) {
      if (e.value("language", "python") != in.language) continue;  // a Python service copies Python entries
      const std::string name = e["name"].get<std::string>();
      if (!entries.count(name)) entries[name] = e;
    }
  }
  if (in.language == "js") return generate_js(in, who, by_test_bench, entries);
  if (in.language != "python") throw IrError("generate: no generator for " + in.language + " (python or js)");
  auto store_code = [&](const std::string& name) {
    if (!entries.count(name)) throw IrError("generate: the store has no " + name);
    std::ifstream f(fs::path(entries[name]["path"].get<std::string>()) / "code.py");
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
  };

  const std::string case_name = plan["case"].get<std::string>();
  const std::string case_resource = case_name.substr(case_name.find(' ') + 1);
  std::string singular = case_resource;
  if (singular.size() > 1 && singular.back() == 's') singular.pop_back();
  const std::string service = ans.value("service", "generated");
  const json& systems = ans["systems"];
  const json& answers = ans["answers"];
  std::set<std::string> used_entries;

  std::ostringstream py;
  py << "# GENERATED by `optum generate`: do not edit. Change the plan or its answers, have them approved, and\n"
     << "# generate again (the same plan, answers and store give this same file).\n"
     << "#\n"
     << "# Replaces: " << target << (plan.contains("replaces") ? " (" + [&] { std::string r; for (const auto& x : plan["replaces"]) r += (r.empty() ? "" : ", ") + x.get<std::string>(); return r; }() + ")" : std::string()) << "\n"
     << "# Plan: " << hash << " (" << plan["cases"].dump() << " " << case_resource << " of evidence), approved by " << who[0] << " and "
     << who[1] << " (audit: " << subject << ")\n"
     << (by_test_bench ? "# !! TEST BENCH: approved by the test bench's automated approver, not by people. For the test company\n"
                         "# !! only: never run this for a real company; a real plan needs two people's approval.\n" : "")
     << "# Answers: " << sha16(ans.dump()) << "\n";
  for (const auto& [about, an] : ans["answers"].items()) {
    if (about.rfind("untied: ", 0) == 0) py << "# Left out, answered unrelated: " << about.substr(8) << ": " << an.value("why", "") << "\n";
    if (about.rfind("path: ", 0) == 0) py << "# Path answered: " << about.substr(6) << "\n#   -> " << an["decision"].get<std::string>() << ": " << an.value("why", "") << "\n";
  }
  py
     << "# Every step below names its plan step and where each value comes from, with its support.\n"
     << "import functools\nimport http.server\nimport json\nimport os\nimport socket\nimport sys\nimport threading\nimport time\nimport urllib.parse\n\n"
     << "sys.path.insert(0, os.environ.get(\"OPTUM_PLATFORM\", \"/platform\"))\n"
     << "from optum_platform import ClaimLost, Platform  # noqa: E402  (the platform standards: transactions, idempotency, audit)\n\n";

  // Clients, copied from the store.
  for (const auto& [sys, cfg] : systems.items()) {
    const std::string kind = cfg["kind"].get<std::string>();
    const std::string entry = kind == "odoo-jsonrpc" ? "odoo_rpc"
                              : kind == "rest"       ? "rest_json"
                              : kind == "graphql"    ? "graphql_json"
                              : kind == "soap"       ? "soap_xml"
                                                     : "";
    if (kind == "grpc")
      throw IrError("generate: gRPC systems can't be generated for yet: a message is read without its schema, and writing one "
                    "back needs the .proto (numbers' wire types); give the service's .proto, or keep the system's calls by hand");
    if (entry.empty()) throw IrError("generate: no client in the store for systems of kind " + kind);
    if (used_entries.insert(entry).second) {
      const std::string code = store_code(entry);
      py << "# --- from the function store: " << entry << " (" << entries[entry]["origin"].get<std::string>() << ")\n" << code << "\n";
    }
  }
  py << "\n# --- configuration: from the environment (secrets never in code)\n"
     << "SERVICE = " << json(service).dump() << "\n"
     << "ACTOR = " << json("generated:" + target).dump() << "\n"
     << "SHADOW = os.environ.get(\"MODE\", \"shadow\") == \"shadow\"  # shadow: compute everything, write nothing (drafts)\n";
  for (const auto& [sys, cfg] : systems.items()) {
    const std::string U = upper(sys);
    py << U << "_URL = os.environ.get(" << json(cfg["url_env"].get<std::string>()).dump() << ", "
       << json(cfg.value("url_default", "")).dump() << ")\n";
    const std::string ckind = cfg["kind"].get<std::string>();
    if (ckind == "rest" || ckind == "graphql" || ckind == "soap") {
      if (ckind == "soap") py << "\n\ndef call_" << sys << "(operation, path, fields, headers=None):\n";
      else py << "\n\ndef call_" << sys << "(method, path, body=None, params=None, headers=None):\n";
      std::string auth = "None";
      if (cfg.contains("auth_env")) {
        py << "    auth = (os.environ[" << json(cfg["auth_env"][0].get<std::string>()).dump() << "], os.environ["
           << json(cfg["auth_env"][1].get<std::string>()).dump() << "])\n";
        auth = "auth";
      }
      if (cfg.contains("headers_env")) {
        // Credentials sent as headers (an API token): {"Header": "ENV"} or {"Header": {"env": "ENV", "prefix": "Bearer "}}.
        py << "    headers = dict(headers or {})\n";
        for (const auto& [h, v] : cfg["headers_env"].items()) {
          const std::string env = v.is_string() ? v.get<std::string>() : v["env"].get<std::string>();
          const std::string prefix = v.is_object() ? v.value("prefix", "") : "";
          py << "    headers[" << json(h).dump() << "] = " << (prefix.empty() ? "" : json(prefix).dump() + " + ") << "os.environ["
             << json(env).dump() << "]\n";
        }
      }
      if (ckind == "graphql")  // a refusal inside an HTTP 200 raises (GraphQLRefused)
        py << "    return graphql_json(" << U << "_URL + path, body, auth=" << auth << ", headers=headers)\n\n\n";
      else if (ckind == "soap")
        py << "    return soap_xml(" << U << "_URL + path, operation, fields, namespace=" << json(cfg.value("namespace", "")).dump()
           << ", auth=" << auth << ", headers=headers)\n\n\n";
      else
        py << "    return rest_json(method, " << U << "_URL + path, auth=" << auth << ", body=body, params=params, headers=headers)\n\n\n";
    } else {
      py << "\n\ndef call_" << sys << "(model, method, args, kwargs=None):\n"
         << "    return odoo_rpc(" << U << "_URL, os.environ[" << json(cfg["db_env"].get<std::string>()).dump() << "], int(os.environ["
         << json(cfg["uid_env"].get<std::string>()).dump() << "]), os.environ[" << json(cfg["password_env"].get<std::string>()).dump()
         << "], model, method, args, kwargs)\n\n\n";
    }
  }
  py << "PLATFORM = Platform(os.environ[\"SERVICE_DSN\"], service=SERVICE,\n"
     << "                    migrations=os.path.join(os.path.dirname(os.path.abspath(__file__)), \"migrations\"))\n"
     << "PLATFORM.migrate()\n\n\n"
     << "class NotReady(Exception):\n    \"\"\"The case isn't in the state the work starts from yet: the sender should retry.\"\"\"\n\n\n"
     << "class NotFound(Exception):\n    \"\"\"A lookup the plan's answers say must find something found nothing.\"\"\"\n\n\n"
     << "def write(case_id, step, label, payload, call):\n"
     << "    \"\"\"A write to a kept system; in shadow mode recorded as a draft instead (its result stands in for the real one).\"\"\"\n"
     << "    if SHADOW:\n"
     << "        with PLATFORM.transaction(ACTOR) as tx:\n"
     << "            tx.execute(\"insert into generated_drafts (case_id, step, operation, payload) values (%s, %s, %s, %s)\",\n"
     << "                       (str(case_id), step, label, json.dumps(payload)))\n"
     << "        return f\"draft:{case_id}:{step}\"\n"
     << "    return call()\n\n\n";
  {
    std::string deps;
    for (const auto& [sys, cfg] : systems.items())
      deps += (deps.empty() ? "" : ", ") + json(sys).dump() + ": " + json(cfg.value("url_env", "")).dump();
    py << "DEPENDENCIES = {" << deps << "}  # the kept systems the plan calls, by their address's setting\n" << hooks_python();
    for (const auto& [sys, cfg] : systems.items()) py << "call_" << sys << " = instrumented(" << json(sys).dump() << ", call_" << sys << ")\n";
    py << "\n\n";
  }

  // Helpers for what the plan saw, each emitted only where a step needs it.
  bool any_only_if = false, any_query = false, any_norm = false;
  for (const auto& [about, an] : answers.items()) any_only_if = any_only_if || (an.is_object() && an.contains("when_not_found") && an["when_not_found"] != "create");
  for (const auto& st : plan["steps"]) {
    any_only_if = any_only_if || st.contains("only_if");
    for (const auto& f : st["fields"]) {
      any_query = any_query || f["path"].get<std::string>().starts_with("query.");
      any_norm = any_norm || f["source"].contains("normalised");
    }
  }
  const json& trig = answers["trigger"];
  const bool poll = trig.contains("poll");
  bool any_value_if = false;
  for (const auto& st : plan["steps"]) any_value_if = any_value_if || (st.contains("only_if") && st["only_if"].contains("field"));
  if (any_value_if) {
    py << "def value_at(get):\n"
       << "    \"\"\"A value in a read's answer, or None where the answer doesn't hold it.\"\"\"\n"
       << "    try:\n"
       << "        return get()\n"
       << "    except (KeyError, IndexError, TypeError):\n"
       << "        return None\n\n\n";
  }
  if (any_only_if) {
    py << "def found(result):\n"
       << "    \"\"\"Whether a read found anything (the plan's rule): a count above zero; a list, bare or wrapped under\n"
       << "    list/records/data/items/results; a total or count above zero beside it; any other non-empty value.\"\"\"\n"
       << "    if isinstance(result, dict):\n"
       << "        for k in (\"total\", \"count\"):\n"
       << "            if isinstance(result.get(k), (int, float)) and not isinstance(result.get(k), bool):\n"
       << "                return result[k] > 0\n"
       << "        for k in (\"list\", \"records\", \"data\", \"items\", \"results\"):\n"
       << "            if isinstance(result.get(k), list):\n"
       << "                return len(result[k]) > 0\n"
       << "    return bool(result)\n\n\n";
  }
  if (any_query) {
    py << "def bracket_query(params, prefix=\"\"):\n"
       << "    \"\"\"Query parameters from their nested form ({\"where\": [{\"value\": x}]}) to bracketed keys (where[0][value]=x).\"\"\"\n"
       << "    out = {}\n"
       << "    for k, v in (params.items() if isinstance(params, dict) else enumerate(params)):\n"
       << "        key = f\"{prefix}[{k}]\" if prefix else str(k)\n"
       << "        if isinstance(v, (dict, list)):\n"
       << "            out.update(bracket_query(v, key))\n"
       << "        else:\n"
       << "            out[key] = v\n"
       << "    return out\n\n\n";
  }
  if (any_norm) {
    py << "def norm_text(value):\n"
       << "    \"\"\"A copy trimmed and lower-cased, as the plan saw the old component send it.\"\"\"\n"
       << "    return str(value).strip().lower() if value is not None else \"\"\n\n\n";
  }
  if (poll) {
    py << "def records_of(body):\n"
       << "    \"\"\"The records a list read returned: a bare list, or one wrapped under list/records/data/items/results.\"\"\"\n"
       << "    if isinstance(body, dict):\n"
       << "        for k in (\"list\", \"records\", \"data\", \"items\", \"results\"):\n"
       << "            if isinstance(body.get(k), list):\n"
       << "                return body[k]\n"
       << "    return body if isinstance(body, list) else []\n\n\n"
       << "def record_id(record):\n"
       << "    \"\"\"A record's id: under id, Id or ID.\"\"\"\n"
       << "    for k in (\"id\", \"Id\", \"ID\"):\n"
       << "        if record.get(k) is not None:\n"
       << "            return record[k]\n"
       << "    return None\n\n\n";
  }

  // The work for one case.
  const json& case_read = ans["case_read"];
  py << "def run(case_id, event):\n"
     << "    # The " << singular << ", read by id (answers: case_read: " << case_read.value("why", "") << ")\n"
     << "    " << singular << " = call_" << case_read["system"].get<std::string>() << "(\"GET\", "
     << json(case_read["path"].get<std::string>().substr(0, case_read["path"].get<std::string>().find("{}"))).dump()
     << " + str(case_id))\n";
  for (const auto& pc : plan["preconditions"]) {
    const std::string field = pc["field"].get<std::string>();
    // Past the starting state, the work was done (by this service or another): nothing to do. Before
    // it, the work can't start yet: the sender retries.
    const std::string now = py_access(field, singular, "");
    py << "    # Precondition (plan): " << field << " is " << json(pc["value"]).dump() << " when the work starts (" << pc["support"].get<std::string>() << ");\n"
       << "    # the lifecycle (plan, from the order of statuses seen): " << plan.value("lifecycle", ojson::array()).dump() << "\n"
       << "    lifecycle = " << py_literal(json::parse(plan.value("lifecycle", ojson::array()).dump())) << "\n"
       << "    if " << now << " != " << py_literal(pc["value"]) << ":\n"
       << "        if " << now << " in lifecycle and " << py_literal(pc["value"]) << " in lifecycle and lifecycle.index(" << now
       << ") > lifecycle.index(" << py_literal(pc["value"]) << "):\n"
       << "            return {\"case\": str(case_id), \"skipped\": " << json("already past " + pc["value"].get<std::string>()).dump() << " + \": \" + str(" << now << ")}\n"
       << "        raise NotReady(" << json(field + " is not " + pc["value"].get<std::string>() + " yet").dump() << ")\n";
  }

  // Answers that replace a field's value (a lookup by a stable key) are computed first.
  std::map<std::string, std::string> replaced;  // "step label → path" about -> variable
  int a = 0;
  for (const auto& [about, an] : answers.items()) {
    if (!an.contains("lookup")) continue;
    const auto& l = an["lookup"];
    const std::string var = "a" + std::to_string(++a);
    py << "    # Answer to \"" << about << "\": " << an.value("why", "") << "\n"
       << "    found = call_" << l["system"].get<std::string>() << "(" << json(l["model"].get<std::string>()).dump()
       << ", \"search\", [" << py_literal(l["domain"]) << "], {\"limit\": 1})\n"
       << "    if not found:\n        raise NotFound(" << json(l["model"].get<std::string>() + " " + l["domain"].dump()).dump() << ")\n"
       << "    " << var << " = found[0]\n";
    replaced[about] = var;
  }

  // The guard: a write that is one per case by a natural key, checked first by an earlier read.
  long check_step = 0;
  std::set<long> guarded;
  for (const auto& st : plan["steps"]) {
    if (st["access"] != "write") continue;
    for (const auto& f : st["fields"]) {
      if (f["source"]["kind"] != "template" || f["source"]["from"] != singular + ".id") continue;
      for (const auto& r : plan["steps"]) {
        if (r["n"] >= st["n"] || r["access"] != "read" || r["system"] != st["system"]) continue;
        for (const auto& rf : r["fields"]) {
          if (rf["source"]["kind"] == "template" && rf["source"]["from"] == singular + ".id") check_step = r["n"].get<long>();
        }
      }
      if (check_step) guarded.insert(st["n"].get<long>());
    }
  }
  // Later steps that use a guarded step's result are guarded too.
  for (const auto& st : plan["steps"]) {
    for (const auto& f : st["fields"]) {
      if (f["source"]["kind"] != "lookup") continue;
      const std::string from = f["source"]["from"].get<std::string>();
      const long src = std::stol(from.substr(4, from.find('.') - 4));
      if (guarded.count(src)) guarded.insert(st["n"].get<long>());
    }
  }

  bool in_guard = false;
  long open_only_if = 0;  // the read deciding the open "only if it found nothing" block
  for (const auto& st : plan["steps"]) {
    const long n = st["n"].get<long>();
    const std::string label = st["label"].get<std::string>();
    const std::string op = st["operation"].get<std::string>();
    const std::string sys = st["system"].get<std::string>();
    std::string ind = "    ";
    const long only_if = st.contains("only_if") ? st["only_if"]["step"].get<long>() : 0;
    if (only_if) {
      if (only_if != open_only_if) {
        // The branch the plan found (and the answers confirmed): made only when the read found nothing.
        std::string names;
        for (const auto& o : plan["steps"]) {
          if (o.contains("only_if") && o["only_if"]["step"].get<long>() == only_if) names += "r" + std::to_string(o["n"].get<long>()) + " = ";
        }
        py << "    " << names << "None\n";
        if (st["only_if"].contains("field")) {
          // A value of another read's answer decides it (the CRM's tier is "vip"); a missing value is not that value.
          const std::string field = st["only_if"]["field"].get<std::string>();
          py << "    # Only if step " << only_if << " answered " << field << " = " << st["only_if"]["equals"].dump()
             << " (plan: " << st["only_if"]["support"].get<std::string>() << ")\n"
             << "    if value_at(lambda: " << py_access("step" + std::to_string(only_if) + ".result." + field, singular, "") << ") == "
             << py_literal(st["only_if"]["equals"]) << ":\n";
        } else {
          py << "    # Only if step " << only_if << " found nothing (plan: " << st["only_if"]["support"].get<std::string>() << ")\n"
             << "    if not found(r" << only_if << "):\n";
        }
        open_only_if = only_if;
      }
      ind = "        ";
    } else {
      open_only_if = 0;
    }
    if (!only_if && guarded.count(n) && !in_guard) {
      py << "    # One per " << singular << " (plan standards): only if step " << check_step << " found none\n"
         << "    if not r" << check_step << ":\n";
      in_guard = true;
    }
    if (in_guard && !guarded.count(n)) in_guard = false;
    if (in_guard && !only_if) ind = "        ";
    py << ind << "# Step " << n << ": " << label << " (" << sys << ", " << st["access"].get<std::string>() << ")\n";
    const bool loop = st.contains("for_each");
    if (loop) {
      // Once per item of a list of the case (the plan: made once per item in every case).
      const std::string over = st["for_each"]["over"].get<std::string>();
      py << ind << "#   once per item of " << over << " (plan: " << st["for_each"]["support"].get<std::string>() << ")\n"
         << ind << "r" << n << " = []\n"
         << ind << "for it in " << py_access(over, singular, "") << ":\n";
      ind += "    ";
    }
    Shape root;
    for (const auto& f : st["fields"]) {
      const std::string path = f["path"].get<std::string>();
      const auto& src = f["source"];
      const std::string about = op + " → " + path;
      std::string expr, why;
      const std::string kind = src["kind"].get<std::string>();
      // The list the field sits in, if any: its source's list is what the loop runs over.
      const auto toks = tokens(path);
      std::string iter;
      if (kind == "copy" || kind == "lookup") {
        const std::string from = src["from"].get<std::string>();
        if (from.find("[*]") != std::string::npos) iter = from.substr(0, from.find("[*]"));
      }
      if (replaced.count(about)) {
        expr = replaced[about];
        why = "answer: found by a stable key";
      } else if (kind == "copy" || kind == "lookup") {
        expr = py_access(src["from"].get<std::string>(), singular, iter);
        why = kind + " of " + src["from"].get<std::string>();
        if (src.contains("normalised")) {
          expr = "norm_text(" + expr + ")";
          why += ", " + src["normalised"].get<std::string>();
        }
      } else if (kind == "template") {
        const std::string text = src["text"].get<std::string>();
        const std::string pre = text.substr(0, text.find('{')), suf = text.substr(text.find('}') + 1);
        expr = (pre.empty() ? "" : json(pre).dump() + " + ") + "str(" + py_access(src["from"].get<std::string>(), singular, "") + ")" +
               (suf.empty() ? "" : " + " + json(suf).dump());
        why = "pattern " + text;
      } else if (kind == "constant") {
        expr = py_literal(src["value"]);
        why = "constant";
      } else {
        throw IrError("generate: " + about + " has no source (" + kind + ") and no answer");
      }
      py << ind << "#   " << path << " <- " << why << " (" << f["support"].get<std::string>() << ")\n";
      Shape* cur = &root;
      for (const auto& t : toks) {
        // The list a [*] runs over comes from the fields with a list source; a constant in the same
        // list (a structural code) takes it from them.
        if (t.kind == Tok::Star && cur->star_over.empty() && !iter.empty()) cur->star_over = py_access(iter, singular, "");
        cur = child(*cur, t);
      }
      cur->leaf = expr;
    }
    std::function<void(const Shape&)> check_lists = [&](const Shape& sh) {
      if (sh.star && sh.star_over.empty()) throw IrError("generate: " + label + " has a list whose items no source explains");
      for (const auto& [k, c] : sh.keys) check_lists(*c);
      for (const auto& [i, c] : sh.items) check_lists(*c);
      if (sh.star) check_lists(*sh.star);
    };
    check_lists(root);
    // A search whose "nothing found" has an answer.
    std::string after;
    for (const auto& [about, an] : answers.items()) {
      if (!an.contains("when_not_found")) continue;
      for (const auto& other : plan["steps"]) {
        for (const auto& f : other["fields"]) {
          if (other["operation"].get<std::string>() + " → " + f["path"].get<std::string>() != about) continue;
          const std::string from = f["source"].value("from", "");
          if (from.rfind("step" + std::to_string(n) + ".", 0) != 0) continue;
          if (an["when_not_found"] == "create") {
            const auto& c = an["create"];
            std::string vals = "{";
            bool first = true;
            for (const auto& [k, v] : c["values"].items()) {
              vals += (first ? "" : ", ") + json(k).dump() + ": " + answer_value(v, singular);
              first = false;
            }
            vals += "}";
            after += ind + "if not r" + std::to_string(n) + ":  # answer: " + an.value("why", "create one") + "\n" + ind + "    r" +
                     std::to_string(n) + " = [write(case_id, " + std::to_string(n) + ", " + json("create " + c["model"].get<std::string>()).dump() +
                     ", " + vals + ", lambda: call_" + c["system"].get<std::string>() + "(" + json(c["model"].get<std::string>()).dump() +
                     ", \"create\", [" + vals + "]))]\n";
          } else if (after.find("if not found(r" + std::to_string(n) + "):") == std::string::npos) {
            // found(): the plan's rule for "found nothing" ({"items": []} is a dict, and truthy). Once per lookup.
            after += ind + "if not found(r" + std::to_string(n) + "):  # answer: stop and alert\n" + ind + "    raise NotFound(" +
                     json(about).dump() + ")\n";
          }
        }
      }
    }
    std::string call;
    if (op.starts_with("rpc ")) {
      const std::string mm = op.substr(4);
      const std::string model = mm.substr(0, mm.rfind('.')), method = mm.substr(mm.rfind('.') + 1);
      std::string args = "[]", kwargs = "{}";
      for (auto& [k, c] : root.keys) {
        if (k != "args") continue;
        if (c->items.count(0)) args = emit(*c->items[0]);
        if (c->items.count(1)) kwargs = emit(*c->items[1]);
      }
      call = "call_" + sys + "(" + json(model).dump() + ", " + json(method).dump() + ", p" + std::to_string(n) + ", " + kwargs + ")";
      py << ind << "p" << n << " = " << args << "\n";
    } else if (const auto soap_at = op.find(" (SOAP "); soap_at != std::string::npos) {
      // SOAP: the operation and its fields (the plan's values are the operation's element, read as JSON).
      const std::string path = op.substr(op.find(' ') + 1, soap_at - op.find(' ') - 1);
      const std::string operation = op.substr(soap_at + 7, op.size() - soap_at - 8);
      std::string body = "{}";
      for (auto& [k, c] : root.keys)
        if (k == "body") body = emit(*c);
      call = "call_" + sys + "(" + json(operation).dump() + ", " + json(path).dump() + ", p" + std::to_string(n) + ")";
      py << ind << "p" << n << " = " << body << "\n";
    } else {
      const std::string method = op.substr(0, op.find(' '));
      const std::string path = op.substr(op.find(' ') + 1);
      std::string body = "None", query, headers;
      std::map<std::string, std::string> parts;  // path.id, path.p1...
      for (auto& [k, c] : root.keys) {
        if (k == "body") body = emit(*c);
        if (k == "query") query = emit(*c);
        if (k == "headers") headers = emit(*c);
        if (k == "path") {
          for (auto& [k2, c2] : c->keys) parts[k2] = emit(*c2);
        }
      }
      // The path with each placeholder filled: the last (at the end) is path.id, others path.p1, path.p2...
      std::vector<std::string> pieces;
      for (std::size_t from = 0;;) {
        const auto at = path.find("{}", from);
        pieces.push_back(path.substr(from, at == std::string::npos ? std::string::npos : at - from));
        if (at == std::string::npos) break;
        from = at + 2;
      }
      std::string url = pieces[0].empty() && pieces.size() > 1 ? "" : json(pieces[0]).dump();
      for (std::size_t i = 1; i < pieces.size(); ++i) {
        const std::string name = i + 1 == pieces.size() && pieces[i].empty() ? "id" : "p" + std::to_string(i);
        if (!parts.count(name)) throw IrError("generate: " + label + ": nothing in the plan fills the path's {} (path." + name + ")");
        url += (url.empty() ? "" : " + ") + std::string("str(") + parts[name] + ")" + (pieces[i].empty() ? "" : " + " + json(pieces[i]).dump());
      }
      call = "call_" + sys + "(" + json(method).dump() + ", " + url + ", p" + std::to_string(n) +
             (query.empty() ? "" : ", params=bracket_query(q" + std::to_string(n) + ")") + (headers.empty() ? "" : ", headers=h" + std::to_string(n)) + ")";
      py << ind << "p" << n << " = " << body << "\n";
      if (!query.empty()) py << ind << "q" << n << " = " << query << "\n";
      if (!headers.empty()) py << ind << "h" << n << " = " << headers << "\n";
    }
    const std::string assign = loop ? "r" + std::to_string(n) + ".append(" : "r" + std::to_string(n) + " = ";
    const std::string close = loop ? ")" : "";
    if (st["access"] == "write") {
      py << ind << assign << "write(case_id, " << n << ", " << json(label).dump() << ", p" << n << ", lambda: " << call << ")" << close << "\n";
    } else {
      py << ind << assign << call << close << "\n";
    }
    if (loop) ind = ind.substr(4);
    py << after;
  }
  py << "    return {\"case\": str(case_id), \"shadow\": SHADOW}\n\n\n";

  // The trigger: an event (an HTTP endpoint), or polling the case collection.
  if (poll) {
    const json& pl = trig["poll"];
    const std::string psys = pl["system"].get<std::string>();
    py << "# The trigger (answers: " << trig.value("why", "") << "):\n"
       << "# poll the " << case_resource << " for new ones; each is claimed by its id (done once), and the cursor moves past it\n"
       << "# only once it is done, so a failure is retried by the next poll.\n"
       << "POLL_PATH = " << json(pl["path"].get<std::string>()).dump() << "\n"
       << "POLL_QUERY = " << py_literal(pl.value("query", json::object())) << "  # {last}: the cursor\n"
       << "POLL_EVERY = " << pl.value("every_seconds", 3600) << "\n"
       << "CURSOR_START = os.environ.get(" << json(pl.value("start_after_env", "START_AFTER")).dump() << ", "
       << json(pl.value("start_after_default", "0")).dump() << ")\n\n\n"
       << "def cursor():\n"
       << "    with PLATFORM.transaction(ACTOR) as tx:\n"
       << "        row = tx.execute(\"select value from generated_cursor where name = 'poll'\").fetchone()\n"
       << "    return row[0] if row else CURSOR_START\n\n\n"
       << "def advance(value):\n"
       << "    with PLATFORM.transaction(ACTOR) as tx:\n"
       << "        tx.execute(\"insert into generated_cursor (name, value) values ('poll', %s) \"\n"
       << "                   \"on conflict (name) do update set value = excluded.value\", (str(value),))\n\n\n"
       << "def poll_once():\n"
       << "    last = cursor()\n"
       << "    params = {k: v.replace(\"{last}\", str(last)) if isinstance(v, str) else v for k, v in POLL_QUERY.items()}\n"
       << "    handled = 0\n"
       << "    for found_record in records_of(call_" << psys << "(\"GET\", POLL_PATH, None, params=params)):\n"
       << "        case_id = record_id(found_record)\n"
       << "        claim = PLATFORM.claim(" << json(singular + " ").dump() << " + str(case_id), ACTOR)\n"
       << "        if claim.busy:\n            break  # another worker has it: the next poll goes on from here\n"
       << "        if not claim.done:\n"
       << "            try:\n                result = run(case_id, {})\n"
       << "            except Exception as e:  # noqa: BLE001 (released and the cursor kept: the next poll retries it)\n"
       << "                claim.release(f\"{type(e).__name__}: {e}\")\n                break\n"
       << "            try:  # the case's record lands with the finish, or neither does (the claim was taken over)\n"
       << "                claim.finish(result, also=lambda tx: tx.audit(\"case_handled\", " << json(singular + " ").dump()
       << " + str(case_id), before=None, after=result))\n"
       << "            except ClaimLost:\n                count(\"cases\", \"claim_lost\")\n"
       << "                break  # another worker holds it now: the next poll goes on from here\n"
       << "            handled += 1\n            count(\"cases\", \"handled\")\n"
       << "        advance(case_id)\n"
       << "    return handled\n\n\n"
       << "if __name__ == \"__main__\":\n"
       << "    port = int(os.environ.get(\"PORT\", \"7100\"))  # the hooks: /health, /ready, /metrics\n"
       << "    threading.Thread(target=http.server.ThreadingHTTPServer((\"0.0.0.0\", port), Hooks).serve_forever, daemon=True).start()\n"
       << "    print(f\"{SERVICE} polling every {POLL_EVERY} s ({'shadow' if SHADOW else 'live'}), generated from plan " << hash << "\", flush=True)\n"
       << "    while True:\n"
       << "        try:\n            print(f\"handled {poll_once()}\", flush=True)\n"
       << "        except Exception as e:  # noqa: BLE001 (the next poll tries again)\n"
       << "            print(f\"poll failed: {type(e).__name__}: {e}\", flush=True)\n"
       << "        time.sleep(POLL_EVERY)\n";
  } else {
    const json& ev = answers["trigger"]["event"];
    py << "class Handler(Hooks):\n"
       << "    \"\"\"The trigger (answers: " << answers["trigger"].value("why", "") << "), and the hooks.\"\"\"\n\n"
       << "    def do_POST(self):\n"
       << "        if self.path != " << json(ev["path"].get<std::string>()).dump() << ":\n"
       << "            security_event(\"unknown_path\", method=\"POST\", path=self.path[:100], peer=self.client_address[0])\n"
       << "            return self.answer(404)\n"
       << "        length = self.headers.get(\"content-length\", \"\")\n"
       << "        if not length.isdigit():\n            return self.answer(411)\n"
       << "        if int(length) > int(os.environ.get(\"MAX_EVENT_BYTES\", \"1048576\")):  # refused before it's read\n"
       << "            security_event(\"oversized_event\", bytes=int(length), peer=self.client_address[0])\n            return self.answer(413)\n"
       << "        try:\n            event = json.loads(self.rfile.read(int(length)))\n"
       << "        except ValueError:\n"
       << "            security_event(\"malformed_event\", peer=self.client_address[0])\n            return self.answer(400)\n"
       << "        if not isinstance(event, dict) or event.get(\"type\") != " << json(ev["type"].get<std::string>()).dump() << ":\n"
       << "            count(\"cases\", \"ignored\")\n            return self.answer(200)\n"
       << "        case_id = " << event_access(ev["case_id"].get<std::string>()) << "\n"
       << "        claim = PLATFORM.claim(\"event \" + str(" << event_access(ev["key"].get<std::string>()) << "), ACTOR)\n"
       << "        if claim.done:\n            count(\"cases\", \"duplicate\")\n            return self.answer(200)\n"
       << "        if claim.busy:\n            count(\"cases\", \"busy\")\n            return self.answer(409)\n"
       << "        start = time.monotonic()\n"
       << "        try:\n            result = run(case_id, event)\n"
       << "        except NotReady as e:\n            claim.release(f\"not ready: {e}\")\n            count(\"cases\", \"not_ready\")\n"
       << "            return self.answer(409)\n"
       << "        except Exception as e:  # noqa: BLE001 (released, so the sender's retry can do it; the audit keeps why)\n"
       << "            claim.release(f\"{type(e).__name__}: {e}\")\n            count(\"cases\", \"failed\")\n"
       << "            log_event(\"case_failed\", case=str(case_id), error=type(e).__name__)\n            return self.answer(500)\n"
       << "        try:  # the case's record lands with the finish, or neither does (the claim was taken over)\n"
       << "            claim.finish(result, also=lambda tx: tx.audit(\"case_handled\", " << json(singular + " ").dump()
       << " + str(case_id), before=None, after=result))\n"
       << "        except ClaimLost:\n            count(\"cases\", \"claim_lost\")\n"
       << "            log_event(\"claim_lost\", case=str(case_id))\n            return self.answer(409)\n"
       << "        count(\"cases\", \"handled\")\n"
       << "        log_event(\"case_handled\", case=str(case_id), seconds=round(time.monotonic() - start, 3))\n"
       << "        return self.answer(200)\n\n\n"
       << "if __name__ == \"__main__\":\n"
       << "    port = int(os.environ.get(\"PORT\", \"7100\"))\n"
       << "    print(f\"{SERVICE} on :{port} ({'shadow' if SHADOW else 'live'}), generated from plan " << hash << "\", flush=True)\n"
       << "    http.server.ThreadingHTTPServer((\"0.0.0.0\", port), Handler).serve_forever()\n";
  }

  // Files.
  fs::create_directories(in.out / "migrations");
  std::ofstream(in.out / "service.py") << py.str();
  std::ofstream(in.out / "migrations" / "0001_generated_drafts.up.sql")
      << "-- Writes a shadow run would have made, for comparison with the system it shadows.\n"
      << "create table generated_drafts (\n  id bigserial primary key,\n  case_id text not null,\n  step integer not null,\n"
      << "  operation text not null,\n  payload jsonb not null,\n  at timestamptz not null default now()\n);\n";
  std::ofstream(in.out / "migrations" / "0001_generated_drafts.down.sql") << "drop table generated_drafts;\n";
  if (poll) {
    std::ofstream(in.out / "migrations" / "0002_generated_cursor.up.sql")
        << "-- How far polling has got: the last case done, so the next poll asks only for newer ones.\n"
        << "create table generated_cursor (\n  name text primary key,\n  value text not null\n);\n";
    std::ofstream(in.out / "migrations" / "0002_generated_cursor.down.sql") << "drop table generated_cursor;\n";
  }
  std::ofstream(in.out / "plan.json") << plan.dump(1) << "\n";
  std::ofstream(in.out / "answers.json") << ans.dump(1) << "\n";
  ojson report = ojson::object();
  report["target"] = target;
  report["plan"] = hash;
  report["approved_by"] = who;
  report["approved_on_test_bench"] = by_test_bench;
  report["answers"] = sha16(ans.dump());
  report["store_entries"] = std::vector<std::string>(used_entries.begin(), used_entries.end());
  report["steps"] = plan["steps"].size();
  report["guarded_by_step"] = check_step;
  report["files"] = {"service.py", "migrations/0001_generated_drafts.up.sql", "migrations/0001_generated_drafts.down.sql",
                     "plan.json", "answers.json"};
  if (poll) report["files"].push_back("migrations/0002_generated_cursor.up.sql"), report["files"].push_back("migrations/0002_generated_cursor.down.sql");
  // The gate's security check, on what was just written: a finding stops here.
  {
    CheckServiceInputs ci;
    ci.dir = in.out;
    const auto sec = check_service(ci);
    report["security"] = {{"passed", sec["passed"]}, {"findings", sec["findings"].size()}, {"not_checked", sec["not_checked"]}};
    if (!sec["passed"].get<bool>())
      throw IrError("generate: the service fails the security check (optum check-service " + in.out.string() + "):\n" + check_service_markdown(sec));
  }
  return report;
}

}  // namespace optum
