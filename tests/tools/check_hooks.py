#!/usr/bin/env python3
"""The hooks in every generated service (docs/plans/services-for-teams.md, "Hooks and monitors"), run for
real: a generated service, Python and JavaScript, started against a stand-in platform and a stand-in
shop. GET /health answers; /ready checks each dependency (the store, the shop reachable, the CRM not
configured: 503, naming it); a case is handled; /metrics counts it and the call to the shop; an unknown
path and a malformed event are security events on stderr; every log line is JSON with no value from
a record (the order's email never appears).

    check_hooks.py OPTUM_BINARY"""
import http.server
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

OPTUM = sys.argv[1]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
STORE = os.path.join(ROOT, "Core", "store")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
run = lambda *a: subprocess.run([OPTUM, *a], capture_output=True, text=True)  # noqa: E731
EMAIL = "jane.doe@shop.example"

S = "3 of 3 orders"
plan = {"target": "py:sync", "case": "shop orders", "cases": 3, "questions": [], "lifecycle": ["pending", "paid"], "preconditions": [],
        "steps": [{"n": 1, "system": "crm", "operation": "POST /contacts", "label": "the contact", "access": "write",
                   "fields": [{"path": "body.email", "source": {"kind": "copy", "from": "order.email"}, "support": S}]}]}
answers = {"target": "py:sync", "service": "sync", "systems": {"shop": {"kind": "rest", "url_env": "SHOP_URL"}, "crm": {"kind": "rest", "url_env": "CRM_URL"}},
           "case_read": {"system": "shop", "path": "/orders/{}", "why": "the order"},
           "answers": {"trigger": {"event": {"path": "/e", "type": "paid", "case_id": "id", "key": "id"}, "why": "on payment"}}}

FAKE_PY = '''
import contextlib
class _Tx:
    def execute(self, sql, params=None):
        return None
    def audit(self, *a, **k):
        return None
class ClaimLost(Exception):
    pass
class _Claim:
    done = False
    busy = False
    def finish(self, result, also=None):
        if also:
            also(_Tx())
    def release(self, reason): pass
class Platform:
    def __init__(self, *a, **k): pass
    def migrate(self, *a, **k): return 1
    @contextlib.contextmanager
    def transaction(self, actor):
        yield _Tx()
    def claim(self, key, actor):
        return _Claim()
'''
FAKE_JS = '''
class Platform {
  constructor() {}
  async migrate() { return 1; }
  async transaction(actor, fn) { return fn({ execute: async () => ({ rows: [] }), audit: async () => null }); }
  async claim() { return { done: false, busy: false, finish: async (r, also) => (also ? also({ audit: async () => null }) : null), release: async () => null }; }
  async draft() { return null; }
}
class ClaimLost extends Error {}
module.exports = { ClaimLost, Platform };
'''


class Shop(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        data = json.dumps({"id": 7, "email": EMAIL, "status": "paid"}).encode()
        self.send_response(200)
        self.send_header("content-type", "application/json")
        self.send_header("content-length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *a):
        pass


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def fetch(method, url, body=None):
    req = urllib.request.Request(url, data=body, method=method)
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return r.status, r.read().decode()
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode()


shop = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Shop)
threading.Thread(target=shop.serve_forever, daemon=True).start()
shop_url = f"http://127.0.0.1:{shop.server_address[1]}"

with tempfile.TemporaryDirectory() as d:
    pf, af, bench = os.path.join(d, "plan.json"), os.path.join(d, "answers.json"), os.path.join(d, "bench.jsonl")
    json.dump(plan, open(pf, "w"))
    json.dump(answers, open(af, "w"))
    run("audit", "init-test-bench", bench)
    h = run("generate", "--plan", pf, "--hash").stdout.strip()
    run("audit", "approve-test", bench, "--stage", "plan:py:sync", "--step", h, "--reason", "test")
    os.makedirs(os.path.join(d, "fake"))
    open(os.path.join(d, "fake", "optum_platform.py"), "w").write(FAKE_PY)
    open(os.path.join(d, "fake", "optum_platform.js"), "w").write(FAKE_JS)
    langs = [("python", [sys.executable, "service.py"])]
    if shutil.which("node"):
        langs.append(("js", ["node", "service.js"]))
    else:
        print("note: node isn't installed: the JavaScript service's hooks aren't run here")
    for lang, cmd in langs:
        out = os.path.join(d, lang)
        r = run("generate", "--plan", pf, "--answers", af, "--audit", bench, "--store", STORE, "-o", out, "--test-bench", "--language", lang)
        check(r.returncode == 0, f"generate {lang}: {r.stderr[-300:]}")
        if lang == "js":  # pg stands in too: the stand-in platform never opens a pool
            os.makedirs(os.path.join(out, "node_modules", "pg"))
            open(os.path.join(out, "node_modules", "pg", "index.js"), "w").write("class Pool {}\nmodule.exports = { Pool };\n")
        port = free_port()
        env = dict(os.environ, SERVICE_DSN="unused", PORT=str(port), SHOP_URL=shop_url, OPTUM_PLATFORM=os.path.join(d, "fake"),
                   OPTUM_PLATFORM_JS=os.path.join(d, "fake", "optum_platform.js"), MODE="shadow")
        env.pop("CRM_URL", None)
        err_path = os.path.join(d, lang + ".err")
        p = subprocess.Popen(cmd, cwd=out, env=env, stdout=subprocess.DEVNULL, stderr=open(err_path, "w"))
        base = f"http://127.0.0.1:{port}"
        try:
            for _ in range(100):
                try:
                    socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                    break
                except OSError:
                    time.sleep(0.1)
            st, body = fetch("GET", base + "/health")
            check(st == 200 and json.loads(body).get("status") == "ok", f"{lang}: /health: {st} {body}")
            st, body = fetch("GET", base + "/ready")
            rd = json.loads(body) if body else {}
            check(st == 503 and rd.get("checks", {}).get("store") == "ok" and rd["checks"].get("shop") == "ok"
                  and "not configured" in rd["checks"].get("crm", ""), f"{lang}: /ready, each dependency: {st} {body}")
            st, _ = fetch("POST", base + "/e", json.dumps({"type": "paid", "id": 7}).encode())
            check(st == 200, f"{lang}: a case handled: {st}")
            st, _ = fetch("POST", base + "/admin", b"{}")
            check(st == 404, f"{lang}: an unknown path: {st}")
            st, _ = fetch("POST", base + "/e", b"{not json")
            check(st == 400, f"{lang}: a malformed event: {st}")
            try:
                st, _ = fetch("POST", base + "/e", json.dumps({"type": "paid", "id": 8, "pad": "x" * 2_000_000}).encode())
            except (urllib.error.URLError, ConnectionError):
                st = "reset"
            check(st in (413, "reset"), f"{lang}: an event over the size limit is refused: {st}")
            st, metrics = fetch("GET", base + "/metrics")
            check(st == 200 and 'optum_cases_total{service="sync",outcome="handled"} 1' in metrics, f"{lang}: /metrics counts the case: {metrics}")
            check('optum_calls_total{service="sync",operation="shop GET"} 1' in metrics, f"{lang}: and the call to the shop: {metrics}")
        finally:
            p.terminate()
            p.wait(timeout=10)
        err = open(err_path).read()
        lines = [json.loads(x) for x in err.splitlines() if x.startswith("{")]
        sec = [x.get("event") for x in lines if x.get("kind") == "security"]
        check("unknown_path" in sec and "malformed_event" in sec and "oversized_event" in sec, f"{lang}: security events: {sec} (stderr: {err[-400:]})")
        check(any(x.get("kind") == "case_handled" and x.get("case") == "7" for x in lines), f"{lang}: the case logged: {lines}")
        check(EMAIL not in err, f"{lang}: no value from a record in the logs")
shop.shutdown()

print("hooks: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
