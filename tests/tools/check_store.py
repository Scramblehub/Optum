#!/usr/bin/env python3
"""optum store on the test company's code: the duplicated pure helpers become one entry each, with
both sources, cases that every copy agrees on, in-house origin; impure code is refused with the
reason; verify passes, and flags an entry whose source changed.

    check_store.py OPTUM_BINARY PYTHON"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

OPTUM, PY = sys.argv[1], sys.argv[2]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
with tempfile.TemporaryDirectory() as d:
    code, store = os.path.join(d, "company"), os.path.join(d, "store")
    shutil.copytree(os.path.join(ROOT, "testco", "company"), code)
    # An impure copy pair, to be refused: it calls over HTTP.
    for f in ("crm_sync.py", "crm_catchup.py"):
        with open(os.path.join(code, f), "a") as out:
            out.write("\n\ndef fetch_status(url, retries=3):\n    import requests\n    last = None\n"
                      "    for attempt in range(retries):\n        try:\n            r = requests.get(url, timeout=5)\n"
                      "            last = r.status_code\n            if last == 200:\n                return 'up'\n"
                      "        except requests.RequestException as e:\n            last = str(e)\n"
                      "    return 'down: ' + str(last)\n")
    run = lambda *a: subprocess.run([OPTUM, "store", *a], capture_output=True, text=True)  # noqa: E731
    h = run("harvest", code, "--store", store, "--python", PY, "--adapter",
            f"{PY} {os.path.join(ROOT, 'Core', 'adapters', 'n8n', 'optum_n8n.py')}")
    check(h.returncode == 0, f"harvest runs: {h.stderr}")
    out = json.loads(h.stdout)
    added = {a["function"]: a for a in out["added"]}
    check(set(added) == {"clean_address", "normalize_email", "to_e164"}, f"three helpers harvested: {sorted(added)}")
    check(all(a["copies"] == 2 for a in added.values()), "each from its two copies")
    skipped = {s["function"]: s["reason"] for s in out["skipped"]}
    check("fetch_status" in skipped and "HTTP" in skipped["fetch_status"], f"the HTTP-calling copies refused, with why: {skipped}")
    e = json.load(open(os.path.join(store, "python", "normalize_email", "entry.json")))
    check(e["origin"] == "in-house:company" and len(e["sources"]) == 2 and all(len(s["sha256"]) == 64 for s in e["sources"]),
          "in-house origin, both sources hashed")
    check(any("same outputs" in x for x in e["evidence"]), "evidence that the copies agree")
    cases = json.load(open(os.path.join(store, "python", "normalize_email", "cases.json")))
    check({"args": ["  Mixed   Case  "], "result": {"value": None}} in cases or len(cases) >= 3, "edge cases pinned")
    v = run("verify", "--store", store, "--code", code, "--python", PY)
    check(v.returncode == 0 and v.stdout.count("ok    ") == 3, f"verify passes: {v.stdout}")
    # A third-party entry ranks after the in-house ones.
    tp = os.path.join(store, "python", "aaa_vendor")
    os.makedirs(tp)
    json.dump({"name": "aaa_vendor", "language": "python", "origin": "third-party:MIT", "signature": "def aaa_vendor(x):",
               "sources": [], "cases": 1}, open(os.path.join(tp, "entry.json"), "w"))
    open(os.path.join(tp, "code.py"), "w").write("def aaa_vendor(x):\n    return x\n")
    json.dump([{"args": [1], "result": {"value": 1}}], open(os.path.join(tp, "cases.json"), "w"))
    names = [l.split()[0] for l in run("list", "--store", store).stdout.splitlines()]
    check(names[-1] == "aaa_vendor", f"in-house first, third-party last: {names}")
    # A source edited after harvest: verify flags the entry.
    p = os.path.join(code, "vip_report.py")
    text = open(p).read()
    open(p, "w").write(text.replace("def normalize_email(email):", "def normalize_email(email):\n    email = email or ''"))
    v = run("verify", "--store", store, "--code", code, "--python", PY)
    check(v.returncode == 1 and "normalize_email has changed since it was harvested" in v.stdout and "clean_address" not in
          [l.split(":")[0].split()[-1] for l in v.stdout.splitlines() if l.startswith("FAIL")], f"only the changed entry flagged: {v.stdout}")
if fails:
    sys.exit("FAIL:\n  " + "\n  ".join(fails))
print("optum store: helpers harvested with evidence, impure code refused, in-house first, stale sources flagged")
