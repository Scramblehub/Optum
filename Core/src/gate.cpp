// optum gate: the gate's checks on a generated service, as one command (gate.hpp).
#include "optum/gate.hpp"

#include <chrono>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>

#include "optum/check_service.hpp"
#include "optum/ir.hpp"
#include "optum/process.hpp"
#include "optum/provenance.hpp"

namespace optum {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using ojson = nlohmann::ordered_json;

std::string read_all(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// The hooks, run: the service started on a stand-in platform (no database, no network but its own
// port), in a clean environment (none of the operator's variables, so no secret of theirs reaches it),
// and probed. It reports what it saw; the gate judges (hooks_run_findings).
const char* kHookProbe = R"PY(
import json, os, socket, subprocess, sys, tempfile, time, urllib.error, urllib.request
service, lang, event_path = sys.argv[1], sys.argv[2], sys.argv[3]
PY_STUB = """
import contextlib
class ClaimLost(Exception):
    pass
class _Tx:
    def execute(self, sql, params=None):
        return None
    def audit(self, *a, **k):
        return None
class _Claim:
    done = False
    busy = False
    generation = 1
    def finish(self, result, also=None):
        if also:
            also(_Tx())
    def release(self, reason):
        pass
    def renew(self):
        pass
class Platform:
    def __init__(self, *a, **k):
        pass
    def migrate(self, *a, **k):
        return 0
    @contextlib.contextmanager
    def transaction(self, actor):
        yield _Tx()
    def claim(self, key, actor):
        return _Claim()
    def person(self, identity):
        return "person:0000000000000000"
"""
JS_STUB = """
class ClaimLost extends Error {}
class Platform {
  constructor() {}
  async migrate() { return 0; }
  async transaction(actor, fn) { return fn({ execute: async () => ({ rows: [] }), audit: async () => null }); }
  async claim() { return { done: false, busy: false, generation: 1, finish: async (r, also) => (also ? also({ audit: async () => null }) : null), release: async () => null, renew: async () => null }; }
  async draft() { return null; }
}
module.exports = { ClaimLost, Platform };
"""
out = {"started": False}
with tempfile.TemporaryDirectory() as d:
    open(os.path.join(d, "optum_platform.py"), "w").write(PY_STUB)
    open(os.path.join(d, "optum_platform.js"), "w").write(JS_STUB)
    os.makedirs(os.path.join(d, "node_modules", "pg"))
    open(os.path.join(d, "node_modules", "pg", "index.js"), "w").write("class Pool {}\nmodule.exports = { Pool };\n")
    try:
        import importlib.util
        if importlib.util.find_spec("requests") is None:
            open(os.path.join(d, "requests.py"), "w").write("")
    except Exception:
        pass
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "PORT": str(port), "SERVICE_DSN": "stand-in", "MODE": "shadow",
           "OPTUM_PLATFORM": d, "OPTUM_PLATFORM_JS": os.path.join(d, "optum_platform.js"), "NODE_PATH": os.path.join(d, "node_modules"),
           "PYTHONPATH": d, "PYTHONDONTWRITEBYTECODE": "1", "EVENT_AUTH": "gateway", "GATEWAY_ADDRESSES": "127.0.0.1"}
    cmd = [sys.executable, "service.py"] if lang == "python" else ["node", "service.js"]
    err = open(os.path.join(d, "stderr"), "w+")
    try:
        p = subprocess.Popen(cmd, cwd=service, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=err)
    except OSError as e:
        print(json.dumps({"not_run": f"{cmd[0]}: {e}"}))
        sys.exit(0)
    def fetch(method, path, body=None):
        try:
            with urllib.request.urlopen(urllib.request.Request(f"http://127.0.0.1:{port}{path}", data=body, method=method), timeout=10) as r:
                return [r.status, r.read().decode("utf-8", "replace")[:4000]]
        except urllib.error.HTTPError as e:
            return [e.code, e.read().decode("utf-8", "replace")[:4000]]
        except Exception as e:
            return [0, type(e).__name__]
    try:
        for _ in range(150):
            if p.poll() is not None:
                break
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                out["started"] = True
                break
            except OSError:
                time.sleep(0.1)
        if out["started"]:
            out["health"] = fetch("GET", "/health")
            out["ready"] = fetch("GET", "/ready")
            out["metrics"] = fetch("GET", "/metrics")
            out["unknown"] = fetch("POST", "/optum-gate-unknown-path", b"{}")[0]
            if event_path:
                out["malformed"] = fetch("POST", event_path, b"{not json")[0]
            time.sleep(0.3)
    finally:
        if p.poll() is None:
            p.terminate()
            try:
                p.wait(timeout=10)
            except subprocess.TimeoutExpired:
                p.kill()
        out["exit"] = p.returncode
    err.seek(0)
    text = err.read()
    out["security_events"] = []
    for line in text.splitlines():
        try:
            e = json.loads(line)
        except ValueError:
            continue
        if isinstance(e, dict) and e.get("kind") == "security":
            out["security_events"].append(e.get("event"))
    out["stderr_tail"] = text[-600:]
print(json.dumps(out))
)PY";

ojson hooks_run_findings(const json& r, bool has_event_path) {
  ojson f = ojson::array();
  if (!r.value("started", false)) {
    f.push_back({{"run", "the service didn't start (or didn't listen) on the stand-in platform"}, {"exit", r.value("exit", json())},
                 {"stderr", r.value("stderr_tail", "")}});
    return f;
  }
  auto status = [&](const char* k) { return r.contains(k) && r[k].is_array() ? r[k][0].get<int>() : r.value(k, 0); };
  auto body = [&](const char* k) { return r.contains(k) && r[k].is_array() ? r[k][1].get<std::string>() : std::string(); };
  const json health = json::parse(body("health"), nullptr, false);
  if (status("health") != 200 || !health.is_object()) f.push_back({{"run", "GET /health didn't answer 200 with a JSON object"}, {"got", status("health")}});
  const json ready = json::parse(body("ready"), nullptr, false);
  if ((status("ready") != 200 && status("ready") != 503) || !ready.is_object() || !ready.contains("checks"))
    f.push_back({{"run", "GET /ready didn't answer 200 or 503 with its checks"}, {"got", status("ready")}});
  if (status("metrics") != 200 || body("metrics").find("optum_") == std::string::npos)
    f.push_back({{"run", "GET /metrics didn't answer 200 with the service's metrics"}, {"got", status("metrics")}});
  if (r.value("unknown", 0) != 404) f.push_back({{"run", "POST to an unknown path didn't answer 404"}, {"got", r.value("unknown", 0)}});
  std::set<std::string> ev;
  for (const auto& e : r.value("security_events", json::array()))
    if (e.is_string()) ev.insert(e.get<std::string>());
  if (!ev.count("unknown_path")) f.push_back({{"run", "no security event logged for the unknown path"}});
  if (has_event_path) {
    if (r.value("malformed", 0) != 400) f.push_back({{"run", "a malformed event didn't answer 400"}, {"got", r.value("malformed", 0)}});
    if (!ev.count("malformed_event")) f.push_back({{"run", "no security event logged for the malformed event"}});
  }
  return f;
}

ojson check(const char* name, const char* what, const ojson& findings, const std::string& not_run = "") {
  ojson c = {{"check", name}, {"what", what}};
  if (!not_run.empty()) {
    c["status"] = "not run";
    c["why"] = not_run;
  } else {
    c["status"] = findings.empty() ? "pass" : "fail";
    c["findings"] = findings;
  }
  return c;
}

// A path expression as a template: "/orders/" + str(case_id) -> /orders/{}.
std::string path_template(const std::string& expr) {
  std::string out;
  std::stringstream ss(expr);
  static const std::regex literal(R"(^\s*(["'`])([^"'`]*)\1\s*$)");
  for (std::string part; std::getline(ss, part, '+');) {
    std::smatch m;
    if (std::regex_match(part, m, literal)) out += m[2].str();
    else out += "{}";
  }
  return out;
}

bool path_matches(const std::string& code, const std::string& plan) {
  if (code == plan) return true;
  // A plan path's parameters ({}, {id}, :id) match any segment.
  std::vector<std::string> a, b;
  for (auto [s, v] : {std::pair<const std::string*, std::vector<std::string>*>{&code, &a}, {&plan, &b}}) {
    std::stringstream ss(s->substr(0, s->find('?')));
    for (std::string seg; std::getline(ss, seg, '/');)
      if (!seg.empty()) v->push_back(seg);
  }
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const bool param = b[i].front() == '{' || b[i].front() == ':' || a[i].find("{}") != std::string::npos;
    if (!param && a[i] != b[i]) return false;
  }
  return true;
}

}  // namespace

ojson gate(const GateInputs& in) {
  const bool js = fs::exists(in.service / "service.js");
  const fs::path code_file = in.service / (js ? "service.js" : "service.py");
  const bool feature = !fs::exists(in.service / "plan.json") && fs::exists(in.service / "feature.json");
  if (!fs::exists(code_file) || (!feature && !fs::exists(in.service / "plan.json")))
    throw IrError(in.service.string() + ": not a generated service or a feature service (no service file, plan.json or feature.json)");
  const std::string code = read_all(code_file);
  const json plan = feature ? json{{"steps", json::array()}} : json::parse(read_all(in.service / "plan.json"));
  ojson checks = ojson::array();
  const std::string no_plan = "a feature service has no plan: built by people (feature.json)";

  // plan and provenance: from the provenance report.
  ProvenanceInputs pi{in.service, in.stores, in.allowed_licences, in.audit_log};
  const ojson prov = feature ? ojson{{"findings", ojson::array()}, {"plan", "none (a feature service)"}} : provenance(pi);
  ojson plan_f = ojson::array(), prov_f = ojson::array();
  for (const auto& f : prov["findings"]) {
    const std::string k = f["finding"].get<std::string>();
    (k.find("plan") != std::string::npos ? plan_f : prov_f).push_back(f);
  }
  std::set<long> steps;
  for (const auto& st : plan["steps"]) steps.insert(st["n"].get<long>());
  static const std::regex step_in_code(R"(\br(\d+)\s*=)");
  std::set<long> in_code;
  for (auto it = std::sregex_iterator(code.begin(), code.end(), step_in_code); it != std::sregex_iterator(); ++it) in_code.insert(std::stol((*it)[1]));
  for (const long n : in_code)
    if (!steps.count(n)) plan_f.push_back({{"finding", "code for no plan step"}, {"step", n}});
  checks.push_back(check("plan", "every plan step in the code, and nothing the plan doesn't have", plan_f, feature ? no_plan : ""));

  // contracts: every write to a system is a plan step's operation.
  std::vector<std::pair<std::string, std::string>> plan_ops;  // method, path
  for (const auto& st : plan["steps"]) {
    const std::string op = st.value("operation", "");
    const auto sp = op.find(' ');
    if (sp != std::string::npos) plan_ops.emplace_back(op.substr(0, sp), op.substr(sp + 1, op.find(' ', sp + 1) - sp - 1));
  }
  static const std::regex call(R"(call_(\w+)\(\s*["'](POST|PUT|PATCH|DELETE)["']\s*,\s*([^,)]+))");
  ojson contract_f = ojson::array();
  std::size_t line_no = 0;
  std::istringstream lines(code);
  for (std::string line; std::getline(lines, line);) {
    ++line_no;
    for (auto it = std::sregex_iterator(line.begin(), line.end(), call); it != std::sregex_iterator(); ++it) {
      const std::string method = (*it)[2], path = path_template((*it)[3]);
      bool ok = false;
      for (const auto& [m, p] : plan_ops) ok = ok || (m == method && path_matches(path, p));
      if (!ok)
        contract_f.push_back({{"line", line_no}, {"system", (*it)[1].str()}, {"operation", method + " " + path},
                              {"why", "a write no plan step has: the old glue never made it"}});
    }
  }
  checks.push_back(check("contracts", "every write the code makes is one the plan has", contract_f, feature ? no_plan : ""));

  // standards: the platform's idempotency, audit, transactions; migrations reversible.
  ojson std_f = ojson::array();
  if (code.find(".claim(") == std::string::npos) std_f.push_back({{"missing", "idempotency: no claim on the work's key"}});
  if (code.find(".audit(") == std::string::npos) std_f.push_back({{"missing", "audit: nothing written to the audit"}});
  if (code.find(".transaction(") == std::string::npos) std_f.push_back({{"missing", "transactions: no write in a transaction"}});
  if (fs::is_directory(in.service / "migrations"))
    for (const auto& e : fs::directory_iterator(in.service / "migrations")) {
      const std::string n = e.path().filename().string();
      if (n.ends_with(".up.sql") && !fs::exists(e.path().parent_path() / (n.substr(0, n.size() - 7) + ".down.sql")))
        std_f.push_back({{"missing", "a migration's way down"}, {"migration", n}});
    }
  checks.push_back(check("standards", "the platform standards: idempotency, audit, transactions, reversible migrations", std_f));

  // secrets and security: check-service, split by kind; personal data in code and fixtures.
  CheckServiceInputs ci{in.service, in.allowed_modules};
  const ojson sec = check_service(ci);
  ojson secret_f = ojson::array(), danger_f = ojson::array();
  for (const auto& f : sec["findings"]) (f["kind"] == "secret" ? secret_f : danger_f).push_back(f);
  static const std::regex email(R"([A-Za-z0-9._%+-]+@([A-Za-z0-9-]+\.)+[A-Za-z]{2,})");
  for (const auto& e : fs::recursive_directory_iterator(in.service)) {
    if (!e.is_regular_file()) continue;
    const std::string name = e.path().filename().string();
    if (name == "plan.json" || name == "answers.json" || name == "polish.jsonl" || name == "feature.json") continue;  // the plan names fields, not people
    const std::string ext = e.path().extension().string();
    if (ext != ".py" && ext != ".js" && ext != ".json" && ext != ".jsonl" && ext != ".sql" && ext != ".csv") continue;
    std::ifstream f(e.path());
    std::size_t n = 0;
    for (std::string l; std::getline(f, l);) {
      ++n;
      for (auto it = std::sregex_iterator(l.begin(), l.end(), email); it != std::sregex_iterator(); ++it) {
        const std::string domain = (*it)[0].str().substr((*it)[0].str().find('@') + 1);
        if (domain.ends_with("example.com") || domain.ends_with("example.org") || domain.ends_with(".invalid") || domain.ends_with(".test")) continue;
        secret_f.push_back({{"file", fs::relative(e.path(), in.service).string()}, {"line", n}, {"rule", "personal-data"},
                            {"why", "an email address in the code or its fixtures: personal data stays out of the source"}, {"text", "[masked]"}});
      }
    }
  }
  checks.push_back(check("secrets", "no keys, tokens or personal data in the code or its fixtures", secret_f));
  checks.push_back(check("security", "no dangerous calls; every dependency reviewed", danger_f));

  // syntax: the language's own compiler.
  {
    ojson syn = ojson::array();
    std::string not_run;
    for (const auto& e : fs::recursive_directory_iterator(in.service)) {
      if (!e.is_regular_file()) continue;
      const std::string ext = e.path().extension().string();
      std::vector<std::string> argv;
      if (ext == ".py") argv = {"python3", "-c", "import ast,sys; ast.parse(open(sys.argv[1]).read(), sys.argv[1])", e.path().string()};
      else if (ext == ".js") argv = {"node", "--check", e.path().string()};
      else continue;
      ProcessResult r;
      try {
        r = run_process(argv, "", std::chrono::seconds(60));
      } catch (const IrError&) {
        not_run = argv[0] + " isn't installed";
        continue;
      }
      if (r.exit_code != 0) {
        std::string err = r.err.size() > 400 ? r.err.substr(r.err.size() - 400) : r.err;
        syn.push_back({{"file", fs::relative(e.path(), in.service).string()}, {"error", err}});
      }
    }
    checks.push_back(check("syntax", "the language's compiler reads every file", syn, syn.empty() ? not_run : ""));
  }

  checks.push_back(check("provenance", "every store entry's origin and licence known; no vendor text across the wall", prov_f, feature ? no_plan : ""));

  // replay: the report, when given.
  if (in.replay_report.empty()) {
    checks.push_back(check("replay", "every recorded case equivalent", ojson::array(), "no replay report given (optum replay run -f json, then --replay)"));
  } else {
    const json rr = json::parse(read_all(in.replay_report), nullptr, false);
    if (rr.is_discarded() || !rr.contains("summary")) throw IrError(in.replay_report.string() + ": not a replay report (optum replay run -f json)");
    ojson rf = ojson::array();
    for (const auto& c : rr.value("cases", json::array()))
      if (c.value("verdict", "") == "differs") rf.push_back({{"case", c.value("case", json()).dump()}, {"why", c.value("why", "")}});
    if (rr["summary"].value("equivalent", 0) == 0 && rf.empty()) rf.push_back({{"why", "no case was equivalent: nothing replayed"}});
    ojson c = check("replay", "every recorded case equivalent", rf);
    c["summary"] = ojson::parse(rr["summary"].dump());
    checks.push_back(c);
  }
  {
    ojson hook_f = ojson::array();
    for (const char* route : {"\"/health\"", "\"/ready\"", "\"/metrics\""})
      if (code.find(route) == std::string::npos) hook_f.push_back({{"missing", std::string("the ") + route + " hook"}});
    if (code.find(js ? "securityEvent(" : "security_event(") == std::string::npos) hook_f.push_back({{"missing", "security events"}});
    if (code.find(js ? "logEvent(" : "log_event(") == std::string::npos) hook_f.push_back({{"missing", "structured logs"}});
    // The source holding the hooks' text isn't the hooks working: run the service and probe them.
    std::string event_path;
    if (feature) {
      event_path = "/events";
    } else if (fs::exists(in.service / "answers.json")) {
      const json ans = json::parse(read_all(in.service / "answers.json"), nullptr, false);
      if (ans.is_object() && ans.contains("trigger") && ans["trigger"].contains("event") && ans["trigger"]["event"].contains("path"))
        event_path = ans["trigger"]["event"]["path"].get<std::string>();
    }
    std::string runtime = "run";
    if (hook_f.empty()) {
      ProcessResult pr;
      try {
        pr = run_process({"python3", "-I", "-c", kHookProbe, fs::absolute(in.service).string(), js ? "js" : "python", event_path}, "",
                         std::chrono::seconds(90));
      } catch (const IrError&) {
        pr.exit_code = -1;
      }
      const json r = json::parse(pr.out, nullptr, false);
      if (pr.exit_code != 0 || r.is_discarded()) runtime = "not run: python3 isn't available to probe it";
      else if (r.contains("not_run")) runtime = "not run: " + r["not_run"].get<std::string>();
      else
        for (auto& x : hooks_run_findings(r, !event_path.empty())) hook_f.push_back(std::move(x));
    } else {
      runtime = "not run: the hooks' code is missing";
    }
    ojson c = check("hooks", "health and readiness, metrics, structured logs and security events: in the code, and answering when run", hook_f);
    c["runtime"] = runtime;
    checks.push_back(c);
  }

  bool passed = true;
  for (const auto& c : checks) passed = passed && c["status"] != "fail";
  ojson out = ojson::object();
  out["service"] = in.service.string();
  out["plan"] = prov["plan"];
  out["passed"] = passed;
  out["checks"] = checks;
  out["on_failure"] = "back to Optum with the failure named: fix the generator, the store or the plan, and generate again; never the output by hand";
  return out;
}

std::string gate_markdown(const ojson& r) {
  std::ostringstream s;
  s << "# Gate: " << r["service"].get<std::string>() << "\n\nPlan " << r["plan"].get<std::string>() << ": "
    << (r["passed"].get<bool>() ? "**passed**" : "**failed**") << ".\n\n| Check | Status | |\n|---|---|---|\n";
  for (const auto& c : r["checks"]) {
    s << "| " << c["check"].get<std::string>() << " | " << c["status"].get<std::string>() << " | ";
    if (c.contains("why")) s << c["why"].get<std::string>();
    else if (!c["findings"].empty()) s << c["findings"].size() << " finding(s)";
    else s << c["what"].get<std::string>();
    s << " |\n";
  }
  for (const auto& c : r["checks"])
    if (c.contains("findings") && !c["findings"].empty()) {
      s << "\n## " << c["check"].get<std::string>() << "\n\n";
      for (const auto& f : c["findings"]) s << "- " << f.dump() << "\n";
    }
  if (!r["passed"].get<bool>()) s << "\n" << r["on_failure"].get<std::string>() << ".\n";
  return s.str();
}

}  // namespace optum
