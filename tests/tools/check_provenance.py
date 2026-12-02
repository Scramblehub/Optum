#!/usr/bin/env python3
"""optum provenance (docs/plans/ip-clean-room.md): a generated service, Python and JavaScript, accounted
for part by part (each plan step, its evidence, its line in the code; the store entries copied in,
their origin and licence; the approval), with no finding; then what it must catch: a plan.json that
isn't the plan the code was generated from, vendor text (markup) that crossed the wall into the plan,
and a store entry under a copyleft licence (until that licence is allowed for the customer's use).

    check_provenance.py OPTUM_BINARY"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
STORE = os.path.join(ROOT, "Core", "store")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
run = lambda *a: subprocess.run([OPTUM, *a], capture_output=True, text=True)  # noqa: E731

S = "3 of 3 orders"
plan = {"target": "py:sync", "case": "shop orders", "cases": 3, "questions": [], "lifecycle": ["pending", "paid"], "preconditions": [],
        "steps": [{"n": 1, "system": "crm", "operation": "POST /contacts", "label": "the contact", "access": "write",
                   "fields": [{"path": "body.email", "source": {"kind": "copy", "from": "order.email"}, "support": S},
                              {"path": "body.note", "source": {"kind": "constant", "value": "from the shop"}, "support": S}]},
                  {"n": 2, "system": "crm", "operation": "POST /lines", "label": "each line", "access": "write", "for_each": {"over": "order.lines", "support": S},
                   "fields": [{"path": "body.sku", "source": {"kind": "copy", "from": "order.lines[*].sku"}, "support": S}]}]}
answers = {"target": "py:sync", "service": "sync", "systems": {"shop": {"kind": "rest", "url_env": "SHOP_URL"}, "crm": {"kind": "rest", "url_env": "CRM_URL"}},
           "case_read": {"system": "shop", "path": "/orders/{}", "why": "the order"},
           "answers": {"trigger": {"event": {"path": "/e", "type": "paid", "case_id": "id", "key": "id"}, "why": "on payment"}}}

with tempfile.TemporaryDirectory() as d:
    def generate(p, lang, out, store=STORE):
        pf, af, bench = os.path.join(d, "plan.json"), os.path.join(d, "answers.json"), os.path.join(d, "bench.jsonl")
        json.dump(p, open(pf, "w"))
        json.dump(answers, open(af, "w"))
        if not os.path.exists(bench):
            run("audit", "init-test-bench", bench)
        h = run("generate", "--plan", pf, "--hash").stdout.strip()
        run("audit", "approve-test", bench, "--stage", "plan:py:sync", "--step", h, "--reason", "test")
        r = run("generate", "--plan", pf, "--answers", af, "--audit", bench, "--store", store, "-o", out, "--test-bench", "--language", lang)
        check(r.returncode == 0, f"generate {lang}: {r.stderr[-300:]}")

    for lang in ("python", "js"):
        out = os.path.join(d, lang)
        generate(plan, lang, out)
        r = run("provenance", out, "--store", STORE, "-f", "json")
        rep = json.loads(r.stdout) if r.stdout else {}
        check(r.returncode == 0 and rep.get("findings") == [], f"{lang}: accounted for, no finding: {rep.get('findings')}")
        check(all(s["code"] for s in rep.get("steps", [])) and len(rep.get("steps", [])) == 2, f"{lang}: each step found in the code: {[s.get('code') for s in rep.get('steps', [])]}")
        check(rep.get("steps", [{}])[0].get("fields", [{}])[0].get("support") == S, f"{lang}: each value with its evidence")
        ents = {e["name"]: e for e in rep.get("store_entries", [])}
        check(ents.get("rest_json", {}).get("licence") == "Optum's own code", f"{lang}: the store entry, origin and licence: {ents}")
        check(rep.get("approval", {}).get("test_bench") is True and rep["approval"]["audit"].startswith("plan:py:sync/"), f"{lang}: the approval: {rep.get('approval')}")
        check(rep.get("polish") == "no polish session recorded", f"{lang}: polish")

    # A plan.json that isn't the plan the code came from.
    out = os.path.join(d, "python")
    p2 = json.load(open(os.path.join(out, "plan.json")))
    p2["steps"][0]["label"] = "edited after approval"
    json.dump(p2, open(os.path.join(out, "plan.json"), "w"))
    rep = json.loads(run("provenance", out, "--store", STORE, "-f", "json").stdout)
    check(any(f["finding"] == "the code isn't the plan's" for f in rep["findings"]), "an edited plan.json is caught")

    # Vendor text across the wall.
    p3 = json.loads(json.dumps(plan))
    p3["steps"][0]["fields"][1]["source"]["value"] = "<p>Thank you for choosing VendorCRM, the world's leading platform for growing teams.</p>"
    generate(p3, "python", os.path.join(d, "wall"))
    rep = json.loads(run("provenance", os.path.join(d, "wall"), "--store", STORE, "-f", "json").stdout)
    check(any(f["finding"] == "free text crossed the wall?" and "fields[1]" in f["at"] for f in rep["findings"]), f"vendor markup flagged: {rep['findings']}")

    # A copyleft store entry.
    store2 = os.path.join(d, "store2")
    shutil.copytree(STORE, store2)
    e = os.path.join(store2, "python", "rest_json", "entry.json")
    ej = json.load(open(e))
    ej["licence"] = "GPL-3.0"
    json.dump(ej, open(e, "w"))
    generate(plan, "python", os.path.join(d, "gpl"), store2)
    r = run("provenance", os.path.join(d, "gpl"), "--store", store2, "-f", "json")
    check(r.returncode == 1 and any(f["finding"] == "a copyleft licence" for f in json.loads(r.stdout)["findings"]), "a copyleft entry is flagged for counsel")
    r = run("provenance", os.path.join(d, "gpl"), "--store", store2, "--allow-licence", "GPL-3.0")
    check(r.returncode == 0, "allowed once counsel has said it's fine for the customer's use")

print("provenance: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
