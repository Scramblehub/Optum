#!/usr/bin/env python3
"""optum feature-service (docs/plans/polish-layer.md §4): the template for a service no recorded
workflow has. Python and JavaScript: the files (service, migrations up and down, feature.json, a
README); optum gate passes it, with the plan, contracts and provenance not run (no plan: built by
people) and the standards, hooks, secrets, security and syntax checked; the Python template runs
against a stand-in platform: /health answers, an event is handled once (the second time a
duplicate), /metrics counts both. A bad name, a bad --system and a folder that isn't empty are
refused.

    check_feature_service.py OPTUM_BINARY"""
import hashlib
import hmac
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
run = lambda *a: subprocess.run([OPTUM, *a], capture_output=True, text=True)  # noqa: E731

FAKE_PY = '''
import contextlib
import os
def _log(what):  # the test reads this: was the database touched?
    if os.environ.get("FAKE_PLATFORM_LOG"):
        with open(os.environ["FAKE_PLATFORM_LOG"], "a") as f:
            f.write(what + "\\n")
class _Tx:
    def execute(self, sql, params=None): return None
    def audit(self, *a, **k): return None
class ClaimLost(Exception):
    pass
class _Claim:
    def __init__(self, done): self.done, self.busy = done, False
    def finish(self, result, also=None): _DONE.add(self.key)
    def release(self, reason): pass
_DONE = set()
class Platform:
    def __init__(self, *a, **k): _log("constructed")
    def migrate(self, *a, **k):
        _log("migrated")
        return 1
    @contextlib.contextmanager
    def transaction(self, actor):
        yield _Tx()
    def claim(self, key, actor):
        if key == "event explode":
            raise RuntimeError("the database is down")
        c = _Claim(key in _DONE)
        c.key = key
        return c
'''

FAKE_JS = '''
const done = new Set();
class ClaimLost extends Error {}
const log = (what) => process.env.FAKE_PLATFORM_LOG && require("fs").appendFileSync(process.env.FAKE_PLATFORM_LOG, what + "\\n");
class Platform {
  constructor() { log("constructed"); }
  async migrate() { log("migrated"); return 1; }
  async transaction(actor, fn) { return fn({ execute: async () => ({ rows: [] }), audit: async () => null }); }
  async claim(key) {
    if (key === "event explode") throw new Error("the database is down");
    return { done: done.has(key), busy: false, finish: async () => { done.add(key); }, release: async () => null };
  }
}
module.exports = { ClaimLost, Platform };
'''


def fetch(method, url, body=None):
    try:
        with urllib.request.urlopen(urllib.request.Request(url, data=body, method=method), timeout=10) as r:
            return r.status, r.read().decode()
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode()


with tempfile.TemporaryDirectory() as d:
    for lang, code in (("python", "service.py"), ("js", "service.js")):
        out = os.path.join(d, lang)
        r = run("feature-service", "monthly-report", "--language", lang, "--why", "a monthly sales report for the owner", "--system", "shop=SHOP_URL", "-o", out)
        check(r.returncode == 0, f"{lang}: {r.stderr[-300:]}")
        files = sorted(os.listdir(out))
        check(files == ["README.md", "feature.json", "migrations", code], f"{lang}: the files: {files}")
        check(sorted(os.listdir(os.path.join(out, "migrations"))) == ["0001_feature.down.sql", "0001_feature.up.sql"], f"{lang}: migrations up and down")
        fj = json.load(open(os.path.join(out, "feature.json")))
        check(fj["built_by"] == "people" and "attached service" in fj["priced"] and fj["systems"] == {"shop": "SHOP_URL"}, f"{lang}: feature.json: {fj}")
        g = run("gate", out, "-f", "json")
        rep = json.loads(g.stdout or "{}")
        cs = {c["check"]: c["status"] for c in rep.get("checks", [])}
        check(g.returncode == 0 and rep.get("passed") is True, f"{lang}: the gate passes: {cs}")
        check(cs.get("plan") == cs.get("contracts") == cs.get("provenance") == "not run", f"{lang}: no plan: those not run: {cs}")
        check(all(cs.get(k) == "pass" for k in ("standards", "hooks", "secrets", "security", "syntax")), f"{lang}: the rest checked: {cs}")

    # The templates, run: events trusted one declared way, bodies limited.
    fake = os.path.join(d, "fake")
    os.makedirs(fake)
    open(os.path.join(fake, "optum_platform.py"), "w").write(FAKE_PY)
    open(os.path.join(fake, "optum_platform.js"), "w").write(FAKE_JS)
    os.makedirs(os.path.join(d, "js", "node_modules", "pg"))
    open(os.path.join(d, "js", "node_modules", "pg", "index.js"), "w").write("class Pool {}\nmodule.exports = { Pool };\n")
    SECRET = "s" * 40
    langs = [("python", [sys.executable, "service.py"])] + ([("js", ["node", "service.js"])] if shutil.which("node") else [])

    def free_port():
        s_ = socket.socket()
        s_.bind(("127.0.0.1", 0))
        port_ = s_.getsockname()[1]
        s_.close()
        return port_

    def start(lang, cmd, **extra):
        port_ = free_port()
        env = dict(os.environ, SERVICE_DSN="unused", PORT=str(port_), OPTUM_PLATFORM=fake,
                   OPTUM_PLATFORM_JS=os.path.join(fake, "optum_platform.js"), MAX_EVENT_BYTES="2000", **extra)
        for k in ("EVENT_AUTH", "EVENT_SECRET", "GATEWAY_ADDRESSES"):
            if k not in extra:
                env.pop(k, None)
        p_ = subprocess.Popen(cmd, cwd=os.path.join(d, lang), env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        for _ in range(100):
            if p_.poll() is not None:
                break
            try:
                socket.create_connection(("127.0.0.1", port_), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        return p_, f"http://127.0.0.1:{port_}"

    def post(url, body, headers=None):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, data=body, method="POST", headers=headers or {}), timeout=10) as r_:
                return r_.status
        except urllib.error.HTTPError as e:
            return e.code
        except (urllib.error.URLError, ConnectionError):
            return "reset"

    def signed(body, at=None, secret=SECRET):
        at = str(int(time.time()) if at is None else at)
        return {"X-Signature-Time": at, "X-Signature": "sha256=" + hmac.new(secret.encode(), at.encode() + b"." + body, hashlib.sha256).hexdigest()}

    for lang, cmd in langs:
        touched = os.path.join(d, f"{lang}-platform.log")
        p, _ = start(lang, cmd, FAKE_PLATFORM_LOG=touched)
        p.wait(timeout=10)
        check(p.returncode != 0 and "EVENT_AUTH" in p.stderr.read(), f"{lang}: without a declared way to trust events, it doesn't start")
        check(not os.path.exists(touched), f"{lang}: and never connects to the database or migrates it: {open(touched).read() if os.path.exists(touched) else ''}")
        p, base = start(lang, cmd, EVENT_AUTH="hmac", EVENT_SECRET=SECRET)
        try:
            st, body = fetch("GET", base + "/health")
            check(st == 200 and json.loads(body)["service"] == "monthly-report", f"{lang}: /health: {st} {body}")
            ev = json.dumps({"id": "e1", "type": "month_end"}).encode()
            check(post(base + "/events", ev) == 401, f"{lang}: an unsigned event is refused")
            check(post(base + "/events", ev, signed(ev, secret="x" * 40)) == 401, f"{lang}: a wrong signature is refused")
            check(post(base + "/events", ev, signed(ev, at=int(time.time()) - 3600)) == 401, f"{lang}: an old signed event (a replay) is refused")
            other = json.dumps({"id": "e2", "type": "month_end"}).encode()
            check(post(base + "/events", other, signed(ev)) == 401, f"{lang}: a signature for another body is refused")
            check(post(base + "/events", ev, signed(ev)) == 200 and post(base + "/events", ev, signed(ev)) == 200, f"{lang}: a signed event handled, twice answered")
            big = json.dumps({"id": "e3", "pad": "x" * 5000}).encode()
            check(post(base + "/events", big, signed(big)) in (413, "reset"), f"{lang}: a body over the limit is refused")
            boom = json.dumps({"id": "explode", "type": "month_end"}).encode()
            check(post(base + "/events", boom, signed(boom)) == 503 and fetch("GET", base + "/health")[0] == 200,
                  f"{lang}: the database failing on a claim: a 503, and the service still up")
            for bad in (5, "", "x" * 201, {"a": 1}, ["e1"], "line\nbreak"):
                b = json.dumps({"id": bad, "type": "month_end"}).encode()
                check(post(base + "/events", b, signed(b)) == 400, f"{lang}: an id that isn't a plain non-empty string is refused: {bad!r}")
            _, metrics = fetch("GET", base + "/metrics")
            check('outcome="handled"} 1' in metrics and 'outcome="duplicate"} 1' in metrics, f"{lang}: /metrics: once handled, once a duplicate: {metrics}")
        finally:
            p.terminate()
            p.wait(timeout=10)
        for addrs, want in (("127.0.0.1", 200), ("10.9.9.9", 401)):
            p, base = start(lang, cmd, EVENT_AUTH="gateway", GATEWAY_ADDRESSES=addrs)
            try:
                ev = json.dumps({"id": "g-" + addrs, "type": "month_end"}).encode()
                check(post(base + "/events", ev) == want, f"{lang}: gateway {addrs}: an unsigned event from 127.0.0.1 answered {want}")
            finally:
                p.terminate()
                p.wait(timeout=10)

    # --why goes into comments: a line break in it can't start a line of code.
    for lang, ext in (("python", "py"), ("js", "js")):
        out = os.path.join(d, "why-" + lang)
        evil = "a report\nimport os; os.system('touch PWNED')\r\u2028process.exit(9)"
        r = run("feature-service", "why-" + lang, "--language", lang, "--why", evil, "-o", out)
        code = open(os.path.join(out, "service." + ext)).read()
        check(r.returncode == 0 and not any(l.startswith(("import os; os.system", "process.exit")) for l in code.splitlines())
              and "\u2028" not in code, f"{lang}: --why stays in its comment")

    check(run("feature-service", "Monthly Report", "-o", os.path.join(d, "x")).returncode != 0, "a bad name is refused")
    check(run("feature-service", "r", "--system", "shop", "-o", os.path.join(d, "y")).returncode != 0, "a bad --system is refused")
    r = run("feature-service", "again", "-o", os.path.join(d, "python"))
    check(r.returncode != 0 and "not empty" in r.stderr, f"a folder that isn't empty: {r.stderr[-200:]}")

print("feature service: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
