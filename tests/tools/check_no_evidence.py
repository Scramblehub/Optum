#!/usr/bin/env python3
"""Optum never decides on no evidence, or on garbage (the Workshop limits audit, W1, W14, W15):

- a proposal from a model with no recordings says a retired system's use "wasn't observed", never
  "unused", and warns that nothing was recorded;
- optum cost refuses a negative bill, and a measurement that saw no cases;
- a decision on illustrative bills says so in the decision line.

    check_no_evidence.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
FIX = os.path.join(ROOT, "tests", "fixtures", "cost")
fails = []
check = lambda c, w: c or fails.append(w)  # noqa: E731

with tempfile.TemporaryDirectory() as d:
    code = os.path.join(d, "company")
    os.makedirs(code)
    open(os.path.join(code, "sync.py"), "w").write(
        "import requests\n\ndef run():\n    requests.post('http://accounting.example.internal:8069/jsonrpc', json={})\n")
    dep = {"systems": {"accounting": {"subscription": True, "hosts": ["accounting.example.internal:8069"]},
                       "shop": {"subscription": True, "hosts": ["shop.example.internal:8080"]}}, "runs": {"company": ["py:*"]}}
    json.dump(dep, open(os.path.join(d, "dep.json"), "w"))
    m = os.path.join(d, "model.json")
    r = subprocess.run([OPTUM, "model", code, "--deployment", os.path.join(d, "dep.json"), "-f", "json", "-o", m], capture_output=True, text=True)
    check(r.returncode == 0, f"optum model: {r.stderr[-300:]}")
    r = subprocess.run([OPTUM, "proposal", "--stage", "s", "--before", m, "--retire", "accounting", "-f", "json"], capture_output=True, text=True)
    check(r.returncode == 0, f"optum proposal: {r.stderr[-300:]}")
    p = json.loads(r.stdout or "{}")
    retired = [x for x in p.get("deltas", []) if x.get("kind") == "system retired"]
    check(retired and "wasn't observed" in retired[0]["detail"] and "unused" not in retired[0]["detail"],
          f"no recordings: not 'unused': {retired}")
    check(any("no recordings" in w for w in p.get("warnings", [])), f"warns that nothing was recorded: {p.get('warnings')}")

    def cost(inputs, measurements):
        fi, fm = os.path.join(d, "i.json"), os.path.join(d, "m.json")
        json.dump(inputs, open(fi, "w"))
        json.dump(measurements, open(fm, "w"))
        return subprocess.run([OPTUM, "cost", "--measurements", fm, "--inputs", fi, "-f", "json"], capture_output=True, text=True)

    inputs, meas = json.load(open(os.path.join(FIX, "inputs.json"))), json.load(open(os.path.join(FIX, "measurements.json")))
    bad = json.loads(json.dumps(inputs))
    bad["saas"][0]["monthly"] = -50
    r = cost(bad, meas)
    check(r.returncode != 0 and "less than nothing" in r.stderr, f"a negative bill refused: {r.returncode} {r.stderr[-200:]}")
    zero = json.loads(json.dumps(meas))
    zero["cases" if "cases" in zero else "orders"] = 0
    r = cost(inputs, zero)
    check(r.returncode != 0 and "no cases" in r.stderr, f"a measurement with no cases refused: {r.returncode} {r.stderr[-200:]}")
    r = cost(inputs, meas)
    out = json.loads(r.stdout or "{}")
    check(out.get("decision_firm") is False, "illustrative bills: the decision isn't firm")
    md = subprocess.run([OPTUM, "cost", "--measurements", os.path.join(FIX, "measurements.json"), "--inputs", os.path.join(FIX, "inputs.json")],
                        capture_output=True, text=True).stdout
    check("not a decision yet" in md.split("\n\n")[1] if "\n\n" in md else False, "the headline carries the caveat")

if fails:
    print("FAIL:\n  " + "\n  ".join(fails))
    sys.exit(1)
print("no evidence: not 'unused', and warned; cost refuses garbage; illustrative decisions say so")
