#!/usr/bin/env python3
"""Terms (docs/plans/ip-clean-room.md): what a system's terms allow Optum to do, recorded per system in
the deployment after the customer's counsel reads them. optum infer --deployment learns nothing from a
system whose terms forbid observing it, or leave it unclear; optum terms lists each system's
observe/export/probe and exits 1 while one has none recorded.

    check_terms.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731


def rec(tool, t, path):
    return {"recording_version": "0.1", "tool": tool, "started": f"2026-11-20T10:00:{t:02d}.000Z", "duration_ms": 5, "method": "GET",
            "path": path, "query": {}, "request": {"headers": {}, "body": None},
            "response": {"status": 200, "headers": {}, "body": {"id": t}}, "client": "app"}


with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, "rec"))
    for tool in ("shop", "crm", "books"):
        open(os.path.join(d, "rec", tool + ".jsonl"), "w").write("".join(json.dumps(rec(tool, t, "/items/" + str(t))) + "\n" for t in range(1, 4)))
    dep = {"systems": {"shop": {"terms": {"observe": "allowed", "export": "allowed", "probe": "forbidden"}},
                       "crm": {"terms": {"observe": "forbidden"}},
                       "books": {"terms": {"observe": "unclear"}}}}
    depf = os.path.join(d, "deployment.json")
    json.dump(dep, open(depf, "w"))

    r = subprocess.run([OPTUM, "infer", os.path.join(d, "rec"), "-o", os.path.join(d, "out"), "-q", "--deployment", depf], capture_output=True, text=True)
    check(r.returncode == 0, f"infer with terms: {r.stderr}")
    out = sorted(os.listdir(os.path.join(d, "out"))) if os.path.isdir(os.path.join(d, "out")) else []
    check("shop.spec.json" in out, f"the allowed system is learned: {out}")
    check("crm.spec.json" not in out and "books.spec.json" not in out, f"forbidden and unclear are withheld: {out}")
    check("crm" in r.stderr and "books" in r.stderr, f"infer says what it withheld: {r.stderr}")

    r = subprocess.run([OPTUM, "infer", os.path.join(d, "rec"), "-o", os.path.join(d, "all"), "-q"], capture_output=True, text=True)
    check(r.returncode == 0 and "crm.spec.json" in os.listdir(os.path.join(d, "all")), "without a deployment, nothing is withheld")

    r = subprocess.run([OPTUM, "terms", depf], capture_output=True, text=True)
    check(r.returncode == 0, f"every system has terms recorded: exit {r.returncode}")
    check("| shop | allowed | allowed | forbidden |" in r.stdout, f"shop's terms: {r.stdout}")
    check("| books | forbidden |" in r.stdout, f"unclear counts as forbidden: {r.stdout}")

    dep["systems"]["mail"] = {}
    json.dump(dep, open(depf, "w"))
    r = subprocess.run([OPTUM, "terms", depf], capture_output=True, text=True)
    check(r.returncode == 1 and "| mail | not recorded |" in r.stdout, f"a system with no terms: exit 1, named: {r.returncode} {r.stdout}")

print("terms: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
