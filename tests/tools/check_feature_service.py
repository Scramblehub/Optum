#!/usr/bin/env python3
"""optum feature-service (docs/plans/polish-layer.md §4): the template for a service no recorded
workflow has. Python and JavaScript: the files (service, migrations up and down, feature.json, a
README); optum gate passes it, with the plan, contracts and provenance not run (no plan: built by
people) and the standards, hooks, secrets, security and syntax checked; the Python template runs
against a stand-in platform: /health answers, an event is handled once (the second time a
duplicate), /metrics counts both. A bad name, a bad --system and a folder that isn't empty are
refused.

    check_feature_service.py OPTUM_BINARY"""
import json
import os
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
    def __init__(self, *a, **k): pass
    def migrate(self, *a, **k): return 1
    @contextlib.contextmanager
    def transaction(self, actor):
        yield _Tx()
    def claim(self, key, actor):
        c = _Claim(key in _DONE)
        c.key = key
        return c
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

    # The Python template, run.
    fake = os.path.join(d, "fake")
    os.makedirs(fake)
    open(os.path.join(fake, "optum_platform.py"), "w").write(FAKE_PY)
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    env = dict(os.environ, SERVICE_DSN="unused", PORT=str(port), OPTUM_PLATFORM=fake)
    p = subprocess.Popen([sys.executable, "service.py"], cwd=os.path.join(d, "python"), env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        base = f"http://127.0.0.1:{port}"
        st, body = fetch("GET", base + "/health")
        check(st == 200 and json.loads(body)["service"] == "monthly-report", f"/health: {st} {body}")
        ev = json.dumps({"id": "e1", "type": "month_end"}).encode()
        check(fetch("POST", base + "/events", ev)[0] == 200 and fetch("POST", base + "/events", ev)[0] == 200, "an event handled, twice answered")
        _, metrics = fetch("GET", base + "/metrics")
        check('outcome="handled"} 1' in metrics and 'outcome="duplicate"} 1' in metrics, f"/metrics: once handled, once a duplicate: {metrics}")
    finally:
        p.terminate()
        p.wait(timeout=10)

    check(run("feature-service", "Monthly Report", "-o", os.path.join(d, "x")).returncode != 0, "a bad name is refused")
    check(run("feature-service", "r", "--system", "shop", "-o", os.path.join(d, "y")).returncode != 0, "a bad --system is refused")
    r = run("feature-service", "again", "-o", os.path.join(d, "python"))
    check(r.returncode != 0 and "not empty" in r.stderr, f"a folder that isn't empty: {r.stderr[-200:]}")

print("feature service: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
