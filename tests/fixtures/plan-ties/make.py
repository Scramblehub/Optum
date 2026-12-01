#!/usr/bin/env python3
"""Writes the plan-ties fixture (audit W3, W4): py:invoice_sync turns shop orders into invoices.
Each order: a tax lookup made once and reused for every order (its id feeds the invoice), the invoice, one line call
per item, a CRM lookup by email, and a discount only for VIP customers (a condition on another
system's answer). Run it to regenerate recordings/."""
import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))
ORDERS = [
    {"id": 101, "email": "ana@example.com", "total": "30.00", "lines": [{"sku": "MUG-1", "qty": 2, "price": "10.00"}, {"sku": "TEE-2", "qty": 1, "price": "10.00"}]},
    {"id": 102, "email": "bo@example.com", "total": "15.00", "lines": [{"sku": "CAP-3", "qty": 1, "price": "15.00"}]},
    {"id": 103, "email": "cy@example.com", "total": "45.00", "lines": [{"sku": "MUG-1", "qty": 1, "price": "10.00"}, {"sku": "CAP-3", "qty": 1, "price": "15.00"}, {"sku": "BAG-4", "qty": 1, "price": "20.00"}]},
    {"id": 104, "email": "di@example.com", "total": "20.00", "lines": [{"sku": "BAG-4", "qty": 1, "price": "20.00"}]},
    {"id": 105, "email": "ed@example.com", "total": "25.00", "lines": [{"sku": "TEE-2", "qty": 1, "price": "10.00"}, {"sku": "CAP-3", "qty": 1, "price": "15.00"}]},
]
VIP = {"ana@example.com", "cy@example.com", "ed@example.com"}
out = {"shop": [], "accounting": [], "crm": []}
t = [0]


def rec(tool, method, path, query=None, body=None, status=200, resp=None):
    t[0] += 1
    out[tool].append({"recording_version": "0.1", "tool": tool, "started": f"2026-11-22T08:{t[0] // 60:02d}:{t[0] % 60:02d}.000Z", "method": method,
                      "path": path, "query": query or {}, "request": {"headers": {}, "body": body},
                      "response": {"status": status, "body": resp}, "client": "company"})


inv, line_id = 900, 5000
for i, o in enumerate(ORDERS):
    rec("shop", "GET", "/api/orders", {"status": "paid", "after": str(o["id"] - 1)}, resp=[{"id": o["id"]}])
    rec("shop", "GET", f"/api/orders/{o['id']}", resp=o)
    if i == 0:  # looked up once, and reused for every order of the run
        rec("accounting", "GET", "/api/taxes", {"name": "VAT"}, resp={"items": [{"id": 7, "name": "VAT", "rate": "0.20"}]})
    inv += 1
    rec("accounting", "POST", "/api/invoices", body={"order_id": o["id"], "email": o["email"], "tax_id": 7, "total": o["total"]},
        status=201, resp={"id": inv, "order_id": o["id"], "status": "draft"})
    for ln in o["lines"]:
        line_id += 1
        rec("accounting", "POST", f"/api/invoices/{inv}/lines", body={"sku": ln["sku"], "qty": ln["qty"], "unit_price": ln["price"], "tax_id": 7},
            status=201, resp={"id": line_id})
    rec("crm", "GET", "/api/contacts", {"email": o["email"]},
        resp={"items": [{"id": 300 + i, "email": o["email"], "tier": "vip" if o["email"] in VIP else "standard"}]})
    if o["email"] in VIP:
        rec("accounting", "POST", f"/api/invoices/{inv}/discounts", body={"percent": 10, "reason": "vip"}, status=201, resp={"id": 70 + i})
for tool, recs in out.items():
    with open(os.path.join(HERE, "recordings", f"{tool}.jsonl"), "w") as f:
        f.writelines(json.dumps(r) + "\n" for r in recs)
json.dump({"about": "plan-ties fixture: the company's scripts run as \"company\".", "systems": {"shop": {}, "accounting": {}, "crm": {}},
           "runs": {"company": ["py:*"]}}, open(os.path.join(HERE, "deployment.json"), "w"), indent=1)
ops = [("shop", "GET /api/orders", "read", "orders"), ("shop", "GET /api/orders/{}", "read", "orders"), ("accounting", "GET /api/taxes", "read", "taxes"),
       ("accounting", "POST /api/invoices", "write", "invoices"), ("accounting", "POST /api/invoices/{}/lines", "write", "lines"),
       ("crm", "GET /api/contacts", "read", "contacts"), ("accounting", "POST /api/invoices/{}/discounts", "write", "discounts")]
# Another script on the same machine looks contacts up too: the plan can't tell its calls apart, and says so.
json.dump({"about": "plan-ties fixture model", "components": [{"id": "py:invoice_sync", "trigger": "not in the code",
           "operations": [{"system": s, "operation": op, "access": a, "resource": r} for s, op, a, r in ops]},
           {"id": "py:contact_report", "trigger": "not in the code",
            "operations": [{"system": "crm", "operation": "GET /api/contacts", "access": "read", "resource": "contacts"}]}],
           "capabilities": [], "workflows": {"case": "shop orders", "variants": []}}, open(os.path.join(HERE, "model.json"), "w"), indent=1)
