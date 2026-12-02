#!/usr/bin/env python3
"""optum class-request (docs/plans/polish-layer.md §4): a change asked for, classed with its evidence.
Against a model's workflows and a generated service's plan: a change to how invoices are posted
after an order ships touches existing steps (a polish or preference change, the steps named); a
monthly report emailed to the owner matches nothing (a feature service, every workflow searched
listed); one word in common is unclear, for a person. Words are matched singular and lower-cased,
identifiers split (invoiceLines). A request with no words, or nothing to search, is refused.

    check_class_request.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731

model = {"case_kinds": [
    {"case": "shop orders", "cases": 6, "variants": [{"cases": 6, "steps": ["driver: create orders", "glue: set status processing", "warehouse: set status shipped"]}]},
    {"case": "accounting invoices", "cases": 5, "variants": [{"cases": 5, "steps": ["biller: create invoices", "biller: set state posted"]}]},
    {"case": "helpdesk tickets", "cases": 4, "variants": [{"cases": 4, "steps": ["desk: create tickets", "desk: set status closed"]}]}]}

with tempfile.TemporaryDirectory() as d:
    mf = os.path.join(d, "model.json")
    json.dump(model, open(mf, "w"))
    svc = os.path.join(ROOT, "testco", "generated", "orders")

    def classify(text, *extra):
        r = subprocess.run([OPTUM, "class-request", text, "--model", mf, "--service", svc, "-f", "json", *extra], capture_output=True, text=True)
        return r.returncode, (json.loads(r.stdout) if r.stdout else {"stderr": r.stderr})

    rc, r = classify("Post the invoices only once the order has shipped")
    check(rc == 0 and r.get("class") == "polish or preference change", f"a change to existing steps: {r}")
    steps = [c["step"] for c in r.get("closest", [])]
    check(any("posted" in s or "action_post" in s for s in steps), f"the posting step is named: {steps}")
    check("workflow: accounting invoices" in r.get("searched", []) and "plan n8n:orders-to-accounting" in r.get("searched", []), f"searched: {r.get('searched')}")

    rc, r = classify("A monthly sales report emailed to the owner")
    check(rc == 0 and r.get("class") == "feature service" and r.get("closest") == [], f"nothing like it: a feature service: {r}")
    check(len(r.get("searched", [])) == 4 and r.get("steps_searched", 0) >= 10, f"every workflow and plan searched, listed: {r.get('searched')}")

    rc, r = classify("Remind the warehouse team by text message")
    check(r.get("class") == "unclear" and r["closest"] and r["closest"][0]["words_in_common"] == ["warehouse"], f"one word in common: unclear: {r}")

    rc, r = classify("close helpdeskTickets automatically")
    check(r.get("class") == "polish or preference change" and "ticket" in r["closest"][0]["words_in_common"], f"identifiers split, singular: {r.get('closest')}")

    r = subprocess.run([OPTUM, "class-request", "the and of", "--model", mf], capture_output=True, text=True)
    check(r.returncode != 0 and "no words" in r.stderr, f"a request with no words: {r.stderr[-200:]}")
    r = subprocess.run([OPTUM, "class-request", "post invoices"], capture_output=True, text=True)
    check(r.returncode != 0 and "nothing" in r.stderr.lower() or "no workflow" in r.stderr, f"nothing to search: refused: {r.stderr[-200:]}")

    md = subprocess.run([OPTUM, "class-request", "A monthly sales report emailed to the owner", "--model", mf], capture_output=True, text=True).stdout
    check("**feature service**" in md and "## Searched" in md, "the markdown")

print("class request: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
