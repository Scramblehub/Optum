#!/usr/bin/env python3
"""Workflows keep their reads (the Workshop limits audit, #12): a read of the case's record (one record,
or a list holding it) followed by a write for the same case by the same client is read-then-write, and
a value a write sends that the same client read just before is a value flow, from which resource and
field into which. A value read by another client, or read long before, carries nothing. Nor does a
value read from another case's record (a client reads order 1, then invoices order 2 with order 1's
total); and a value from a read tied to no case (a lookup) is only a weak correlation, reported apart.

    check_workflow_reads.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731


def rec(tool, t, method, path, body, resp, client):
    return {"recording_version": "0.1", "tool": tool, "started": f"2026-11-20T{10 + t // 3600:02d}:{t // 60 % 60:02d}:{t % 60:02d}.000Z",
            "duration_ms": 5, "method": method, "path": path, "query": {}, "request": {"headers": {}, "body": body},
            "response": {"status": 200, "headers": {}, "body": resp}, "client": client}


with tempfile.TemporaryDirectory() as d:
    rs = {"shop": [], "accounting": []}
    t = 0
    for i in range(1, 5):
        total = 120.0 + i * 7.25
        rs["shop"].append(rec("shop", t, "POST", "/orders", {"status": "pending", "total": f"{total:.2f}", "email": f"c{i}@example.com"},
                              {"id": i, "status": "pending"}, "driver"))
        rs["shop"].append(rec("shop", t + 5, "PUT", f"/orders/{i}", {"status": "processing"}, {"id": i, "status": "processing"}, "driver"))
        t += 10
    # The glue reads the paid orders (a list), then for each: reads it again, invoices it with its total and
    # email, and completes it.
    orders = [{"id": i, "status": "processing", "total": f"{120.0 + i * 7.25:.2f}", "email": f"c{i}@example.com"} for i in range(1, 5)]
    rs["shop"].append(rec("shop", t, "GET", "/orders", None, orders, "glue"))
    for i in range(1, 5):
        rs["shop"].append(rec("shop", t + 1, "GET", f"/orders/{i}", None, orders[i - 1], "glue"))
        rs["accounting"].append(rec("accounting", t + 2, "POST", "/invoices",
                                    {"order_id": i, "amount": 120.0 + i * 7.25, "customer_email": f"c{i}@example.com"}, {"id": 100 + i}, "glue"))
        rs["shop"].append(rec("shop", t + 3, "PUT", f"/orders/{i}", {"status": "completed"}, {"id": i, "status": "completed"}, "glue"))
        t += 5
    # Another client reads order 1, looks up a tax code, then invoices order 2 with order 1's total.
    rs["shop"].append(rec("shop", t, "GET", "/orders/1", None, orders[0], "mixer"))
    rs["shop"].append(rec("shop", t + 1, "GET", "/tax-codes/std", None, {"id": "std", "code": "VAT-STD-2026"}, "mixer"))
    rs["accounting"].append(rec("accounting", t + 2, "POST", "/invoices",
                                {"order_id": 2, "deposit": 127.25, "tax_code": "VAT-STD-2026"}, {"id": 200}, "mixer"))
    t += 5
    # A reporter reads the same orders but writes a note an hour later: neither read-then-write nor a flow.
    rs["shop"].append(rec("shop", t, "GET", "/orders", None, orders, "reporter"))
    rs["accounting"].append(rec("accounting", t + 3700, "POST", "/notes", {"order_id": 1, "text": "c1@example.com"}, {"id": 900}, "reporter"))
    os.makedirs(os.path.join(d, "rec"))
    for tool, lines in rs.items():
        with open(os.path.join(d, "rec", f"{tool}.jsonl"), "w") as f:
            f.writelines(json.dumps(x) + "\n" for x in lines)
    os.makedirs(os.path.join(d, "code"))
    open(os.path.join(d, "code", "glue.py"), "w").write("def run():\n    pass\n")
    json.dump({"systems": {"shop": {"hosts": ["shop:80"], "terms": {"observe": "allowed"}}, "accounting": {"hosts": ["accounting:80"], "terms": {"observe": "allowed"}}}}, open(os.path.join(d, "dep.json"), "w"))
    out, md = os.path.join(d, "model.json"), os.path.join(d, "model.md")
    base = [OPTUM, "model", os.path.join(d, "code"), "--recordings", os.path.join(d, "rec"), "--deployment", os.path.join(d, "dep.json")]
    r = subprocess.run(base + ["-f", "json", "-o", out], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"optum model: {r.stderr[-300:]}")
    subprocess.run(base + ["-f", "md", "-o", md], check=True, capture_output=True)
    w = json.load(open(out))["workflows"]
    check(w["case"] == "shop orders" and w["cases"] == 4, f"4 orders: {w['case']} {w['cases']}")
    rtw = {(x["actor"], x["read"], x["then"]): x["cases"] for x in w["read_then_write"]}
    check(rtw.get(("glue", "read shop orders", "create invoices")) == 4, f"the glue reads each order, then invoices it: {rtw}")
    check(rtw.get(("glue", "read shop orders", "set status completed")) == 4, f"...and completes it: {rtw}")
    check(not any(a == "reporter" for a, _, _ in rtw), f"the reporter's read is an hour before its write: {rtw}")
    flows = {(x["from"], x["to"]): x["cases"] for x in w["value_flows"]}
    check(flows.get(("shop orders.total", "accounting invoices.amount")) == 4, f"the order's total becomes the invoice's amount ('127.25' is 127.25): {flows}")
    check(flows.get(("shop orders.email", "accounting invoices.customer_email")) == 4, f"the email too: {flows}")
    check(not any(t.startswith("accounting notes") for _, t in flows), f"nothing flows into the reporter's note: {flows}")
    check(not any(t == "accounting invoices.deposit" for _, t in flows), f"order 1's total, written for order 2: not a flow: {flows}")
    corr = {(x["from"], x["to"]): x for x in w.get("value_correlations", [])}
    tc = next((x for (f, t_), x in corr.items() if t_ == "accounting invoices.tax_code" and f.endswith(".code")), {})
    check(tc.get("cases") == 1 and tc.get("strength", "").startswith("weak") and not any(t == "accounting invoices.tax_code" for _, t in flows),
          f"a lookup tied to no case: a weak correlation, not a flow: {corr}")
    text = open(md).read()
    check("Read, then written" in text and "Values carried from a read into a write" in text, "the report shows reads and flows")

print("workflow reads: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
