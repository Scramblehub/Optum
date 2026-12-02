#!/usr/bin/env python3
"""optum generate --language js (a second language, the Workshop limits audit, #3): one plan, generated
as Python and as JavaScript, both run with the same stand-in systems, make the same calls, in the same
order, in two cases that take different branches. The plan has a precondition, a lookup feeding a
write (copied, templated and constant fields, query parameters, a header), a branch on a read that
found nothing, a per-item loop, and a GraphQL step on a branch decided by a value in an answer. Then
the JavaScript service in shadow mode (drafts, no writes) and its event path (claimed once; a
duplicate does nothing). What JavaScript can't generate yet is refused by name.

    check_generate_js.py OPTUM_BINARY"""
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile
import types

OPTUM = sys.argv[1]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
run = lambda *a: subprocess.run([OPTUM, *a], capture_output=True, text=True)  # noqa: E731
NODE = shutil.which("node")
if not NODE:
    print("generate js: skipped (no node)")
    sys.exit(0)

S = "3 of 3 orders"
plan = {"target": "py:sync", "case": "shop orders", "cases": 3, "questions": [], "lifecycle": ["pending", "paid", "done"],
        "preconditions": [{"field": "order.status", "value": "paid", "support": S}],
        "steps": [
            {"n": 1, "system": "shop", "operation": "GET /customers/{}", "label": "the customer", "access": "read",
             "fields": [{"path": "path.id", "source": {"kind": "copy", "from": "order.customer_id"}, "support": S}]},
            {"n": 2, "system": "crm", "operation": "POST /contacts", "label": "the contact", "access": "write",
             "fields": [{"path": "body.email", "source": {"kind": "lookup", "from": "step1.result.email"}, "support": S},
                        {"path": "body.name", "source": {"kind": "template", "text": "Customer {}", "from": "order.customer_id"}, "support": S},
                        {"path": "body.source", "source": {"kind": "constant", "value": "shop"}, "support": S},
                        {"path": "query.where[0].value", "source": {"kind": "copy", "from": "order.id"}, "support": S},
                        {"path": "headers.X-Tag", "source": {"kind": "constant", "value": "sync"}, "support": S}]},
            {"n": 3, "system": "crm", "operation": "POST /leads", "label": "a lead", "access": "write",
             "only_if": {"step": 1, "found": "nothing", "support": "1 of 3 orders"},
             "fields": [{"path": "body.order", "source": {"kind": "copy", "from": "order.id"}, "support": "1 of 3 orders"}]},
            {"n": 4, "system": "crm", "operation": "POST /lines", "label": "each line", "access": "write",
             "for_each": {"over": "order.line_items", "support": S},
             "fields": [{"path": "body.sku", "source": {"kind": "copy", "from": "order.line_items[*].sku"}, "support": S},
                        {"path": "body.order", "source": {"kind": "template", "text": "SO-{}", "from": "order.id"}, "support": S}]},
            {"n": 5, "system": "shopql", "operation": "POST /graphql", "label": "gold mirror", "access": "write",
             "only_if": {"step": 1, "field": "tier", "equals": "gold", "support": "2 of 3 orders"},
             "fields": [{"path": "body.query", "source": {"kind": "constant", "value": "mutation($id: Int) { mirror(id: $id) { id } }"}, "support": S},
                        {"path": "body.variables.id", "source": {"kind": "copy", "from": "order.id"}, "support": S}]}]}
answers = {"target": "py:sync", "service": "sync",
           "systems": {"shop": {"kind": "rest", "url_env": "SHOP_URL", "url_default": "http://shop", "auth_env": ["SHOP_USER", "SHOP_PW"]},
                       "crm": {"kind": "rest", "url_env": "CRM_URL", "url_default": "http://crm"},
                       "shopql": {"kind": "graphql", "url_env": "SHOPQL_URL", "url_default": "http://shopql"}},
           "case_read": {"system": "shop", "path": "/orders/{}", "why": "the order by id"},
           "answers": {"trigger": {"event": {"path": "/events", "type": "order.paid", "case_id": "data.order_id", "key": "id"}, "why": "on payment"}}}
ORDER = {"id": 7, "customer_id": 3, "status": "paid", "line_items": [{"sku": "A"}, {"sku": "B"}]}
CASES = {"gold": {"email": "c@example.com", "tier": "gold"}, "unknown": {"total": 0, "email": "none@example.com", "tier": "basic"}}

with tempfile.TemporaryDirectory() as d:
    pf, af, bench = (os.path.join(d, x) for x in ("plan.json", "answers.json", "bench.jsonl"))
    json.dump(plan, open(pf, "w"))
    json.dump(answers, open(af, "w"))
    run("audit", "init-test-bench", bench)
    h = run("generate", "--plan", pf, "--hash").stdout.strip()
    run("audit", "approve-test", bench, "--stage", "plan:py:sync", "--step", h, "--reason", "test")
    gen = lambda lang, out, a=af: run("generate", "--plan", pf, "--answers", a, "--audit", bench, "--store",  # noqa: E731
                                      os.path.join(ROOT, "Core", "store"), "-o", out, "--test-bench", "--language", lang)
    rp, rj = gen("python", os.path.join(d, "py")), gen("js", os.path.join(d, "js"))
    check(rp.returncode == 0 and rj.returncode == 0, f"both generate: {rp.stderr[-300:]} {rj.stderr[-300:]}")
    check(gen("js", os.path.join(d, "js2")).returncode == 0 and
          open(os.path.join(d, "js", "service.js")).read() == open(os.path.join(d, "js2", "service.js")).read(), "the same JavaScript both times")

    # Python, with stand-ins.
    platform = types.ModuleType("optum_platform")
    platform.ClaimLost = type("ClaimLost", (Exception,), {})
    platform.Platform = type("Platform", (), {"__init__": lambda self, *a, **k: None, "migrate": lambda self: 1})
    sys.modules["optum_platform"] = platform
    sys.modules.setdefault("requests", types.ModuleType("requests"))
    os.environ.update({"SERVICE_DSN": "x", "MODE": "live", "SHOP_USER": "u", "SHOP_PW": "p"})
    spec = importlib.util.spec_from_file_location("gen_py", os.path.join(d, "py", "service.py"))
    svc = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(svc)

    def py_calls(customer):
        calls = []

        def rest(method, url, auth=None, body=None, params=None, headers=None):
            calls.append(["rest", method, url, body, params or None, headers or None, list(auth) if auth else None])
            return ORDER if url.endswith("/orders/7") else customer if "/customers/" in url else {"id": 1}

        def gql(url, body, auth=None, headers=None):
            calls.append(["graphql", url, body])
            return {"data": {}}
        svc.rest_json, svc.graphql_json = rest, gql
        svc.run(7, {})
        return calls

    # JavaScript, with the same stand-ins (and a stand-in platform).
    stub = os.path.join(d, "stub_platform.js")
    open(stub, "w").write('''class Platform {
  constructor() { this.log = []; this.claims = {}; }
  async draft(actor, c, step, op, payload) { this.log.push(["draft", String(c), step, op, payload]); }
  async claim(key) {
    const done = this.claims[key] === "done";
    this.claims[key] = this.claims[key] || "started";
    const self = this;
    return { done, busy: false, async finish(r, also) { if (also) await also({ audit: async (...a) => self.log.push(["audit", a[0], a[1]]) }); self.claims[key] = "done"; self.log.push(["finish", key, r]); }, async release(w) { self.log.push(["release", key, w]); delete self.claims[key]; } };
  }
  async transaction(actor, work) { return work({ audit: async (...a) => this.log.push(["audit", a[0], a[1]]) }); }
}
class ClaimLost extends Error {}
module.exports = { ClaimLost, Platform };
''')
    runner = os.path.join(d, "runner.js")
    open(runner, "w").write('''const svc = require(process.argv[2]);
const ORDER = %s, CASES = %s;
(async () => {
  const out = {};
  for (const [name, customer] of Object.entries(CASES)) {
    const calls = [];
    svc.clients.rest_json = async (method, url, { auth, body, params, headers }) => {
      calls.push(["rest", method, url, body === undefined ? null : body, params && Object.keys(params).length ? params : null,
                  headers && Object.keys(headers).length ? headers : null, auth || null]);
      return url.endsWith("/orders/7") ? ORDER : url.includes("/customers/") ? customer : { id: 1 };
    };
    if (svc.clients.graphql_json) svc.clients.graphql_json = async (url, body) => (calls.push(["graphql", url, body]), { data: {} });
    const { Platform } = require(process.env.OPTUM_PLATFORM_JS);
    svc.use(new Platform());
    await svc.run(7, {});
    out[name] = calls;
  }
  console.log(JSON.stringify(out));
})().catch((e) => { console.error(e); process.exit(1); });
''' % (json.dumps(ORDER), json.dumps(CASES)))
    env = dict(os.environ, OPTUM_PLATFORM_JS=stub, MODE="live")
    r = subprocess.run([NODE, runner, os.path.join(d, "js", "service.js")], capture_output=True, text=True, env=env)
    check(r.returncode == 0, f"the JavaScript service runs: {r.stderr[-500:]}")
    js_out = json.loads(r.stdout) if r.returncode == 0 else {}
    for name, customer in CASES.items():
        p = py_calls(customer)
        j = js_out.get(name)
        check(p == j, f"{name}: the same calls in Python and JavaScript:\n    python {p}\n    js     {j}")
    gold = py_calls(CASES["gold"])
    check(any(c[0] == "graphql" for c in gold) and not any(c[2].endswith("/leads") for c in gold if c[0] == "rest"), "gold: the GraphQL branch, no lead")
    unknown = py_calls(CASES["unknown"])
    check(any(c[2].endswith("/leads") for c in unknown if c[0] == "rest") and not any(c[0] == "graphql" for c in unknown), "unknown: a lead, no GraphQL")

    # Shadow mode and the event path, in JavaScript.
    shadow = os.path.join(d, "shadow.js")
    open(shadow, "w").write('''const svc = require(process.argv[2]);
const { Platform } = require(process.env.OPTUM_PLATFORM_JS);
const p = new Platform();
svc.use(p);
const writes = [];
svc.clients.rest_json = async (method, url) => (method !== "GET" && writes.push(url), url.endsWith("/orders/7") ? %s : { email: "c@example.com", tier: "gold" });
svc.clients.graphql_json = async (url) => (writes.push(url), {});
(async () => {
  const first = await svc.handle({ id: "evt_1", type: "order.paid", data: { order_id: 7 } });
  const again = await svc.handle({ id: "evt_1", type: "order.paid", data: { order_id: 7 } });
  const other = await svc.handle({ id: "evt_2", type: "order.refunded", data: { order_id: 7 } });
  console.log(JSON.stringify({ first, again, other, writes, drafts: p.log.filter((x) => x[0] === "draft").length, log: p.log.map((x) => x[0]) }));
})().catch((e) => { console.error(e); process.exit(1); });
''' % json.dumps(ORDER))
    r = subprocess.run([NODE, shadow, os.path.join(d, "js", "service.js")], capture_output=True, text=True, env=dict(env, MODE="shadow"))
    check(r.returncode == 0, f"shadow run: {r.stderr[-400:]}")
    if r.returncode == 0:
        s = json.loads(r.stdout)
        check(s["writes"] == [] and s["drafts"] == 4, f"shadow: no write reaches a system, each is a draft (contact, 2 lines, GraphQL): {s}")
        check(s["first"] == 200 and s["again"] == 200 and s["log"].count("finish") == 1, f"the event's work done once; the duplicate does nothing: {s}")
        check(s["other"] == 200 and s["log"].count("audit") == 1, f"another event type is acknowledged and left: {s}")

    # Refused by name: what JavaScript can't generate yet.
    odoo = json.loads(json.dumps(answers))
    odoo["systems"]["crm"] = {"kind": "odoo-jsonrpc", "url_env": "X", "db_env": "D", "uid_env": "U", "password_env": "P"}
    oa = os.path.join(d, "odoo.json")
    json.dump(odoo, open(oa, "w"))
    r = gen("js", os.path.join(d, "js3"), oa)
    check(r.returncode != 0 and "odoo-jsonrpc" in r.stderr and "Python" in r.stderr, f"an Odoo system is refused by name: {r.stderr[-200:]}")

print("generate js: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
