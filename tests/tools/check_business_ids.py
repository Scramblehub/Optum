#!/usr/bin/env python3
"""Business-style ids (SO00012, INV-2026-0001) are ids (the Workshop limits audit, W13 and #11): in a
path, a segment is an id when many distinct values with digits appear at that place (cardinality, not
shape), so /orders/SO00012 is one resource, orders, and /orders/count stays a word; in text, an id
that distinctive links a record to its case without the case's word in front ("Payment for SO00013").
Before, every order was a resource of its own and the payments linked to no case.

    check_business_ids.py OPTUM_BINARY"""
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
    rs = {"shop": [], "accounting": []}
    t = 0
    for i in range(12, 18):  # 6 orders, SO00012..SO00017
        so = f"SO{i:05d}"
        rs["shop"].append(rec("shop", t, "POST", "/orders", {"status": "draft"}, {"id": so, "status": "draft"}, "sales"))
        rs["shop"].append(rec("shop", t + 1, "GET", f"/orders/{so}", None, {"id": so, "status": "draft"}, "glue"))
        rs["shop"].append(rec("shop", t + 2, "PUT", f"/orders/{so}", {"status": "confirmed"}, {"id": so, "status": "confirmed"}, "glue"))
        inv = f"INV-2026-{i:04d}"
        rs["accounting"].append(rec("accounting", t + 3, "POST", "/invoices", {"memo": f"Payment for {so}"}, {"id": inv}, "glue"))
        rs["accounting"].append(rec("accounting", t + 4, "PUT", f"/invoices/{inv}", {"state": "posted"}, {"id": inv}, "glue"))
        t += 5
    rs["shop"].append(rec("shop", t, "GET", "/orders/count", None, {"count": 6}, "glue"))  # a word beside the ids: stays one
    os.makedirs(os.path.join(d, "rec"))
    for tool, lines in rs.items():
        with open(os.path.join(d, "rec", f"{tool}.jsonl"), "w") as f:
            f.writelines(json.dumps(x) + "\n" for x in lines)
    # infer: the shop's operations, one resource per kind of thing.
    spec = os.path.join(d, "spec")
    r = subprocess.run([OPTUM, "infer", os.path.join(d, "rec"), "-o", spec], capture_output=True, text=True)
    check(r.returncode == 0, f"optum infer: {r.stderr[-300:]}")
    shop = json.load(open(os.path.join(spec, "shop.spec.json"))) if r.returncode == 0 else {}
    endpoints = sorted(shop.get("operations", {}))
    check("GET /orders/{}" in endpoints and "PUT /orders/{}" in endpoints, f"/orders/SO00012 is /orders/{{}}: {endpoints}")
    check("GET /orders/count" in endpoints, f"/orders/count stays a word: {endpoints}")
    check(not any("SO000" in e for e in endpoints), f"no endpoint per order: {endpoints}")
    acc = json.load(open(os.path.join(spec, "accounting.spec.json"))) if r.returncode == 0 else {}
    aend = sorted(acc.get("operations", {}))
    check("PUT /invoices/{}" in aend and not any("INV-" in e for e in aend), f"/invoices/INV-2026-0012 is /invoices/{{}}: {aend}")
    # model: the orders are the case, and each invoice belongs to its order by the id in its text.
    os.makedirs(os.path.join(d, "code"))
    open(os.path.join(d, "code", "glue.py"), "w").write("def run():\n    pass\n")
    json.dump({"systems": {"shop": {"hosts": ["shop:80"], "terms": {"observe": "allowed"}}, "accounting": {"hosts": ["accounting:80"], "terms": {"observe": "allowed"}}}}, open(os.path.join(d, "dep.json"), "w"))
    out = os.path.join(d, "model.json")
    r = subprocess.run([OPTUM, "model", os.path.join(d, "code"), "--recordings", os.path.join(d, "rec"), "--deployment", os.path.join(d, "dep.json"),
                        "-f", "json", "-o", out], capture_output=True, text=True)
    check(r.returncode == 0, f"optum model: {r.stderr[-300:]}")
    if r.returncode == 0:
        w = json.load(open(out))["workflows"]
        check(w.get("case") == "shop orders" and w.get("cases") == 6, f"6 orders are the cases: {w.get('case')} {w.get('cases')}")
        steps = w.get("variants", [{}])[0].get("steps", [])
        check(any("create invoices" in s for s in steps) and any("set state posted" in s or "invoices" in s for s in steps),
              f"each order's invoice is a step of its case: {steps}")
        check(w.get("writes_not_linked") == 0, f"no write left unlinked: {w.get('writes_not_linked')}, {w.get('linked_by')}")

print("business ids: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
