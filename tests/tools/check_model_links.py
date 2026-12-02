#!/usr/bin/env python3
"""The model ties a record to a case by a number in its text only when the case's own word comes
right before it (the Workshop limits audit, W2): "for order 3" links to order 3; "Payment ref batch 4",
where 4 is another order's id, links nothing.

    check_model_links.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]


def rec(tool, t, method, path, body, resp, client):
    return {"recording_version": "0.1", "tool": tool, "started": f"2026-11-20T10:{t:02d}:00.000Z", "duration_ms": 5, "method": method,
            "path": path, "query": {}, "request": {"headers": {}, "body": body}, "response": {"status": 200, "headers": {}, "body": resp},
            "client": client}


with tempfile.TemporaryDirectory() as d:
    rs = {"shop": [], "accounting": []}
    t = 0
    for i in range(1, 7):
        rs["shop"].append(rec("shop", t, "POST", "/orders", {"status": "pending"}, {"id": i, "status": "pending"}, "driver"))
        rs["shop"].append(rec("shop", t + 1, "PUT", f"/orders/{i}", {"status": "processing"}, {"id": i, "status": "processing"}, "glue"))
        note = f"invoice for order {i}" if i <= 3 else f"Payment ref batch {i - 2}"  # batch numbers that equal other orders' ids
        rs["accounting"].append(rec("accounting", t + 2, "POST", "/invoices", {"note": note}, {"id": 100 + i}, "glue"))
        t += 3
    os.makedirs(os.path.join(d, "rec"))
    for tool, lines in rs.items():
        with open(os.path.join(d, "rec", f"{tool}.jsonl"), "w") as f:
            f.writelines(json.dumps(x) + "\n" for x in lines)
    os.makedirs(os.path.join(d, "code"))
    open(os.path.join(d, "code", "glue.py"), "w").write("def run():\n    pass\n")
    json.dump({"systems": {"shop": {"hosts": ["shop:80"], "terms": {"observe": "allowed"}}, "accounting": {"hosts": ["accounting:80"], "terms": {"observe": "allowed"}}}},
              open(os.path.join(d, "dep.json"), "w"))
    out = os.path.join(d, "model.json")
    r = subprocess.run([OPTUM, "model", os.path.join(d, "code"), "--recordings", os.path.join(d, "rec"), "--deployment", os.path.join(d, "dep.json"),
                        "-f", "json", "-o", out], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"optum model: {r.stderr[-300:]}")
    w = json.load(open(out))["workflows"]
    by_text = sum(v for k, v in w["linked_by"].items() if k.startswith("text"))
    if by_text != 3 or w["writes_not_linked"] != 3:
        sys.exit(f"FAIL: text links {by_text} (want 3: 'order N'), writes not linked {w['writes_not_linked']} (want 3: 'batch N'): {w['linked_by']}")
print("model links: 'order N' links, 'batch N' doesn't")
