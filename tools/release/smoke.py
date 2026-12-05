#!/usr/bin/env python3
r"""Smoke test of a built optum-audit (tools/release/build.sh): it starts, prints its address, serves the
page with its security policy, refuses the API without the token and another Host, answers with it,
then runs the audit through on a sample Chrome history and statement (scan, include, statement, report,
each file downloaded), and stops. --wine runs a Windows .exe under Wine (paths given as Z:\...).

    smoke.py PATH/TO/optum-audit[.exe] [--wine]"""
import http.client
import json
import os
import sqlite3
import subprocess
import sys
import tempfile

exe, wine = sys.argv[1], "--wine" in sys.argv
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
cmd = (["wine"] if wine else []) + [exe, "--no-open"]
def native(path):  # the path as the program sees it: under Wine, the Z: drive is /
    return "Z:" + path.replace("/", "\\") if wine else path


with tempfile.TemporaryDirectory() as root:
    data = os.path.join(root, "data")
    os.makedirs(os.path.join(root, "Default"))
    hist = os.path.join(root, "Default", "History")
    db = sqlite3.connect(hist)
    db.executescript("CREATE TABLE urls (id INTEGER PRIMARY KEY, url TEXT); CREATE TABLE visits (id INTEGER PRIMARY KEY, url INTEGER, visit_time INTEGER, visit_duration INTEGER);")
    db.executemany("INSERT INTO urls VALUES (?, ?)", [(1, "https://app.hubspot.com/x"), (2, "https://calendly.com/y")])
    end = 1796083199  # 2026-11-30, the end of the day
    db.executemany("INSERT INTO visits (url, visit_time, visit_duration) VALUES (?, ?, ?)",
                   [(u, int((end - k * 86400 - 40000 + 11644473600) * 1e6), int(300e6)) for u in (1, 2) for k in (1, 4)])
    db.commit()
    db.close()
    env = dict(os.environ, WINEDEBUG="-all")
    v = subprocess.run((["wine"] if wine else []) + [exe, "--version"], capture_output=True, text=True, env=env, timeout=120)
    check(v.returncode == 0 and v.stdout.startswith("optum-audit "), f"--version: {v.stdout!r} {v.stderr[-300:]}")
    p = subprocess.Popen(cmd + ["--data", native(data), "--test-history", native(hist), "--test-as-of", "2026-11-30"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
    try:
        url = ""
        for _ in range(8):
            line = p.stdout.readline()
            if line.startswith("Open: "):
                url = line[6:].strip()
                break
        check(url.startswith("http://127.0.0.1:"), f"it prints its address: {url!r}")
        host, rest = url[7:].split("/", 1) if url else ("127.0.0.1:1", "#t=")
        token = rest.split("#t=")[-1]

        def req(method, path, headers=None, body=None):
            c = http.client.HTTPConnection(*host.split(":"), timeout=60)
            c.request(method, path, body=body, headers=headers or {})
            r = c.getresponse()
            out = r.read().decode("utf-8", "replace")
            c.close()
            return r.status, out, dict(r.getheaders())

        st, page, hdr = req("GET", "/")
        check(st == 200 and 'data-view="audit"' in page and "default-src 'none'" in hdr.get("Content-Security-Policy", ""), f"the page: {st}")
        check(req("GET", "/api/state")[0] == 403, "the API without the token: refused")
        check(req("GET", "/", {"Host": "evil.example"})[0] == 403, "another Host: refused")
        st, out, _ = req("GET", "/api/state", {"X-Optum-Token": token})
        check(st == 200 and "catalog" in json.loads(out), f"the API with the token: {st}")
        jh = {"X-Optum-Token": token, "Content-Type": "application/json"}
        st, out, _ = req("POST", "/api/scan", jh, json.dumps({"browsers": True, "apps": False}))
        found = {t["vendor"] for t in json.loads(out).get("tools", [])} if st == 200 else set()
        check(st == 200 and {"HubSpot", "Calendly"} <= found, f"a scan reads the sample history: {st} {found} {out[:200]}")
        for v in ("HubSpot", "Calendly"):
            req("POST", "/api/decide", jh, json.dumps({"vendor": v, "decision": "include"}))
        csv = "Date,Description,Amount,Currency\n" + "".join(f"2026-{m}-03,HUBSPOT INC,45,GBP\n2026-{m}-04,CALENDLY,12,GBP\n2026-{m}-05,CORNER SHOP,9.5,GBP\n" for m in ("09", "10", "11"))
        st, out, _ = req("POST", "/api/statement?name=bank.csv", {"X-Optum-Token": token, "Content-Type": "text/csv"}, csv)
        check(st == 200, f"a statement: {st} {out[:200]}")
        st, out, _ = req("POST", "/api/report", jh, "{}")
        rep = json.loads(out) if st == 200 else {}
        check(st == 200 and "£57.00" in rep.get("markdown", ""), f"the report, with the costs: {st} {out[:300]}")
        texts = ""
        for f in rep.get("files", []):
            fs, body, _ = req("GET", "/api/file?name=" + f["name"], {"X-Optum-Token": token})
            check(fs == 200, f"download {f['name']}: {fs}")
            texts += body
        check("HubSpot" in texts and "CORNER SHOP" not in texts, "the files: the tools, not the other spending")
    finally:
        p.terminate()
        try:
            p.wait(timeout=20)
        except subprocess.TimeoutExpired:
            p.kill()
print(f"smoke {os.path.basename(exe)}: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
