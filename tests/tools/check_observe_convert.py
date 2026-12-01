#!/usr/bin/env python3
"""The observer's converter (testco/observe/ebpf/to_recordings.py), on hand-made observer lines:

- a query is decoded before pseudonymising (an encoded email, a%40b.com, never lands in the clear);
- a file path's personal data is pseudonymised, its extension kept;
- each TLS server name is named: a declared tool, a catalog vendor (an undeclared CRM is listed), or
  unknown.

Skipped without the test company's pseudonym key (testco/keys/pseudonym.key, never committed).

    check_observe_convert.py"""
import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
CONV = os.path.join(ROOT, "testco", "observe", "ebpf", "to_recordings.py")
if not os.path.exists(os.path.join(ROOT, "testco", "keys", "pseudonym.key")):
    print("skipped: no testco/keys/pseudonym.key")
    sys.exit(0)
fails = []
check = lambda c, w: c or fails.append(w)  # noqa: E731
P = {"pid": 7, "name": "python", "program": "/company/crm_sync.py", "container": "company"}
lines = [
    {"kind": "http", "via": "socket", "process": P, "started": "2026-11-25T10:00:00.000Z", "duration_ms": 1, "method": "GET",
     "path": "/api/v1/Contact", "query": {"where%5B0%5D%5Bvalue%5D": "jane.doe%40mail.example.net", "maxSize": "1"},
     "request": {"headers": {"host": "crm.testco.internal:8090"}, "body": None},
     "response": {"status": 200, "headers": {"content-type": "application/json"}, "body": "{\"total\": 0, \"list\": []}"}},
    {"kind": "file", "process": P, "at": "2026-11-25T10:00:01.000Z", "op": "rename", "path": "/data/export-jane.doe@mail.example.net.csv.part",
     "to": "/data/report.csv"},
    {"kind": "tls_hello", "process": {**P, "program": "/app/sync.js"}, "at": "2026-11-25T10:00:02.000Z", "server_name": "api.hubapi.com", "port": 443},
    {"kind": "tls_hello", "process": P, "at": "2026-11-25T10:00:03.000Z", "server_name": "api.stripe.com", "port": 443},
    {"kind": "tls_hello", "process": P, "at": "2026-11-25T10:00:04.000Z", "server_name": "unknown.example.io", "port": 443},
]
with tempfile.TemporaryDirectory() as d:
    r = subprocess.run([sys.executable, CONV, d, "--deployment", os.path.join(ROOT, "testco", "deployment.json"), "--tool", "api.stripe.com=stripe"],
                       input="\n".join(json.dumps(x) for x in lines) + "\n", capture_output=True, text=True)
    check(r.returncode == 0, f"converter: {r.stderr[-300:]}")
    everything = "".join(open(os.path.join(d, f)).read() for f in os.listdir(d))
    check("jane.doe" not in everything and "%40" not in everything, "no email in the clear, encoded or not")
    rec = json.loads(open(os.path.join(d, "crm.jsonl")).readline())
    check(set(rec["query"]) == {"where[0][value]", "maxSize"} and rec["query"]["where[0][value]"].endswith("@pseudonym.invalid"),
          f"the query decoded, then pseudonymised: {rec['query']}")
    f = json.loads(open(os.path.join(d, "files.jsonl")).readline())
    check(f["path"].endswith("@pseudonym.invalid.csv.part") and f["to"] == "/data/report.csv", f"a path pseudonymised, its extension kept: {f}")
    dest = json.load(open(os.path.join(d, "destinations.json")))
    by_host = {x["host"]: x for x in dest["destinations"]}
    check(by_host["api.stripe.com"].get("tool") == "stripe" and by_host["api.stripe.com"].get("vendor") == "Stripe", "Stripe: declared, and named")
    check(by_host["api.hubapi.com"].get("vendor") == "HubSpot" and "tool" not in by_host["api.hubapi.com"], "HubSpot: named, not declared")
    check(dest["vendors_not_declared"] == ["HubSpot"] and dest["unknown_hosts"] == ["unknown.example.io"], f"discovery: {dest}")
if fails:
    print("FAIL:\n  " + "\n  ".join(fails))
    sys.exit(1)
print("converter: queries decoded before pseudonymising, paths keep extensions, destinations named")
