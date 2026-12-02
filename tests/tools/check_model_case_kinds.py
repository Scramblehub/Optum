#!/usr/bin/env python3
"""optum model follows every kind of case, not only the one with the most records (the Workshop limits
audit, #4): orders and helpdesk tickets each get their workflow, and each its billing; invoices made
one per order are a kind of their own, marked as made for the orders.

    check_model_case_kinds.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731


def rec(tool, t, method, path, body, resp, client):
    return {"recording_version": "0.1", "tool": tool, "started": f"2026-11-20T{10 + t // 60:02d}:{t % 60:02d}:00.000Z", "duration_ms": 5,
            "method": method, "path": path, "query": {}, "request": {"headers": {}, "body": body},
            "response": {"status": 200, "headers": {}, "body": resp}, "client": client}


with tempfile.TemporaryDirectory() as d:
    rs = {"shop": [], "accounting": [], "helpdesk": [], "payments": []}
    t = 0
    for i in range(1, 7):  # 6 orders, paid by the glue; 5 of them invoiced and the invoices posted
        rs["shop"].append(rec("shop", t, "POST", "/orders", {"status": "pending", "total": 10.0 * i}, {"id": i, "status": "pending"}, "driver"))
        rs["shop"].append(rec("shop", t + 1, "PUT", f"/orders/{i}", {"status": "processing"}, {"id": i, "status": "processing"}, "glue"))
        if i <= 5:
            rs["accounting"].append(rec("accounting", t + 2, "POST", "/invoices", {"order_id": i, "amount_total": 10.0 * i}, {"id": 100 + i}, "biller"))
            rs["accounting"].append(rec("accounting", t + 3, "PUT", f"/invoices/{100 + i}", {"state": "posted"}, {"id": 100 + i}, "biller"))
        t += 4
    for j in range(1, 5):  # 4 tickets, opened by the desk, each charged, then closed
        rs["helpdesk"].append(rec("helpdesk", t, "POST", "/tickets", {"status": "open"}, {"id": j, "status": "open"}, "desk"))
        rs["payments"].append(rec("payments", t + 1, "POST", "/charges", {"ticket_id": j, "amount": 20.0}, {"id": 500 + j}, "support_billing"))
        rs["helpdesk"].append(rec("helpdesk", t + 2, "PUT", f"/tickets/{j}", {"status": "closed"}, {"id": j, "status": "closed"}, "desk"))
        t += 3
    os.makedirs(os.path.join(d, "rec"))
    for tool, lines in rs.items():
        with open(os.path.join(d, "rec", f"{tool}.jsonl"), "w") as f:
            f.writelines(json.dumps(x) + "\n" for x in lines)
    os.makedirs(os.path.join(d, "code"))
    open(os.path.join(d, "code", "glue.py"), "w").write("def run():\n    pass\n")
    json.dump({"systems": {"shop": {"hosts": ["shop:80"], "terms": {"observe": "allowed"}}, "accounting": {"hosts": ["accounting:80"], "terms": {"observe": "allowed"}, "regulated": ["invoices"]},
                           "helpdesk": {"hosts": ["helpdesk:80"], "terms": {"observe": "allowed"}}, "payments": {"hosts": ["payments:80"], "terms": {"observe": "allowed"}, "regulated": ["charges"]}}},
              open(os.path.join(d, "dep.json"), "w"))
    out, md = os.path.join(d, "model.json"), os.path.join(d, "model.md")
    base = [OPTUM, "model", os.path.join(d, "code"), "--recordings", os.path.join(d, "rec"), "--deployment", os.path.join(d, "dep.json")]
    r = subprocess.run(base + ["-f", "json", "-o", out], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"optum model: {r.stderr[-300:]}")
    subprocess.run(base + ["-f", "md", "-o", md], check=True, capture_output=True)
    m = json.load(open(out))
    kinds = {k["case"]: k for k in m["case_kinds"]}
    check([k["case"] for k in m["case_kinds"]] == ["shop orders", "accounting invoices", "helpdesk tickets"],
          f"the kinds, most records first: {[k['case'] for k in m['case_kinds']]}")
    check(m["workflows"]["case"] == "shop orders", "workflows is still the main kind (readers before kinds)")
    check(kinds.get("helpdesk tickets", {}).get("cases") == 4, f"4 tickets followed: {kinds.get('helpdesk tickets', {}).get('cases')}")
    check(kinds.get("accounting invoices", {}).get("part_of") == "shop orders", "invoices are made for the orders' cases")
    check("part_of" not in kinds.get("helpdesk tickets", {}), "tickets are a process of their own")
    tsteps = kinds.get("helpdesk tickets", {}).get("variants", [{}])[0].get("steps", [])
    check(any("create charges" in s for s in tsteps), f"the ticket's charge is a step of its workflow: {tsteps}")
    billing = {c["case"]: c for c in m["capabilities"] if c["name"] == "billing"}
    check(set(billing) == {"shop orders", "helpdesk tickets"}, f"billing for both kinds of case: {sorted(billing)}")
    tb = billing.get("helpdesk tickets", {}).get("outside_the_code", [{}])[0]
    check(tb.get("actor") == "support_billing" and tb.get("cases") == 4, f"the tickets' billing: support_billing, 4 cases: {tb}")
    text = open(md).read()
    check(all(f"## Workflow: {k}" in text for k in kinds), "the report has a workflow per kind")
    check("made for shop orders cases" in text, "the report says what invoices are made for")

print("model case kinds: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
