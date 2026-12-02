#!/usr/bin/env python3
"""The loop back (docs/loop-back.md), end to end on a made-up company of one built service:

- the service calls the shop through helpers the code reader can't follow, so its traffic is its own
  only because the deployment says its client runs nothing else ("runs"), marked as such;
- the deployment says a stage built it ("built"), and the model carries that;
- it re-reads the whole order list every ten minutes (three pages a sweep) while the shop had one
  write: the model finds the schedule, and optum next lists it, where it is, and the round.

    check_loop_back.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731

SERVICE = '''import os
import requests

SHOP_URL = os.environ.get("SHOP_URL", "http://shop.example.internal:8080")


def rest_json(method, url, body=None):
    r = requests.request(method, url, json=body, timeout=60)
    return r.json()


def call_shop(method, path):
    return rest_json(method, SHOP_URL + path)


def sweep():
    for page in (1, 2, 3):
        call_shop("GET", "/wp-json/wc/v3/orders?page=%d" % page)
'''


def rec(at, method, path, query, client, status=200, body=None):
    return {"recording_version": "0.1", "tool": "shop", "started": at, "duration_ms": 5, "method": method, "path": path,
            "query": query, "request": {"headers": {}, "body": body}, "response": {"status": status, "headers": {}, "body": []},
            "client": client}


with tempfile.TemporaryDirectory() as d:
    code, recs = os.path.join(d, "company"), os.path.join(d, "recordings")
    os.makedirs(code)
    os.makedirs(recs)
    open(os.path.join(code, "svc.py"), "w").write(SERVICE)
    lines = []
    for sweep in range(5):  # every 600 s, three pages a sweep
        for page in range(3):
            lines.append(rec(f"2026-11-20T10:{sweep * 10:02d}:{page:02d}.000Z", "GET", "/wp-json/wc/v3/orders",
                             {"page": str(page + 1)}, "svc"))
    lines.append(rec("2026-11-20T10:15:00.000Z", "POST", "/wp-json/wc/v3/orders", {}, "driver", 201, {"status": "pending"}))
    lines.sort(key=lambda r: r["started"])
    with open(os.path.join(recs, "shop.jsonl"), "w") as f:
        f.writelines(json.dumps(r) + "\n" for r in lines)
    dep = {"systems": {"shop": {"subscription": True, "hosts": ["shop.example.internal:8080"], "terms": {"observe": "allowed"}}},
           "runs": {"svc": ["py:svc"]}, "built": {"py:svc": "stage 9 (test)"},
           "actors": {"driver": "customers"}}
    json.dump(dep, open(os.path.join(d, "deployment.json"), "w"))
    model = os.path.join(d, "model.json")
    r = subprocess.run([OPTUM, "model", code, "--recordings", recs, "--deployment", os.path.join(d, "deployment.json"),
                        "-f", "json", "-o", model], capture_output=True, text=True)
    check(r.returncode == 0, f"optum model failed: {r.stderr[-400:]}")
    m = json.load(open(model))
    svc = next(c for c in m["components"] if c["id"] == "py:svc")
    check(svc.get("built") == "stage 9 (test)", f"the component carries who built it, got {svc.get('built')}")
    ops = {o["operation"]: o for o in svc["operations"]}
    get = next((o for k, o in ops.items() if k.startswith("GET /wp-json/wc/v3/orders")), None)
    check(get is not None and get["calls_seen"] == 15, f"the 15 reads are the service's, got {get}")
    check(get is not None and "declared" in get["evidence"], "attributed by the deployment alone: evidence 'declared'")
    check(any("didn't find the call" in e for e in svc["replaceability"].get("evidence", [])), "says the code reader missed the call")
    check(not any(o["client"] == "svc" for o in m["outside_the_code"]), "none of its traffic is left outside the code")
    s = m["scheduled_reads"]
    check(len(s) == 1, f"one schedule, got {s}")
    if s:
        s = s[0]
        check((s["component"], s["sweeps"], s["calls_per_sweep"], s["every_seconds"], s["pages"], s["writes_to_system"]) ==
              ("py:svc", 5, 3, 600, True, 1), f"5 sweeps of 3 pages every 600 s, 1 write: got {s}")

    # The round: what's found, where, and against a previous round.
    prev = os.path.join(d, "previous.json")
    json.dump({"findings": [{"kind": "runs, but writes nothing", "subject": "py:svc"},
                            {"kind": "a paid service nothing uses", "subject": "crm"}]}, open(prev, "w"))
    r = subprocess.run([OPTUM, "next", "--label", "after stage 9", "--model", model, "--previous", prev, "-f", "json"],
                       capture_output=True, text=True)
    check(r.returncode == 0, f"optum next failed: {r.stderr[-400:]}")
    n = json.loads(r.stdout)
    by = {f["kind"]: f for f in n["findings"]}
    sched = by.get("reads on a schedule")
    check(sched is not None and sched["where"] == "built by stage 9 (test)" and sched["round"] == "new since the last round",
          f"the sweep: built by stage 9, new: got {sched}")
    check(sched is not None and "15 calls in all" in sched["evidence"] and "1 writes" in sched["evidence"], "its evidence")
    idle = by.get("runs, but writes nothing")
    check(idle is not None and idle["round"] == "still there", f"the idle service was there last round: got {idle}")
    check(n["gone"] == [{"kind": "a paid service nothing uses", "subject": "crm"}], f"crm's finding is gone: got {n['gone']}")
    check(n["learnt"]["built_by_a_stage"] == [{"component": "py:svc", "built": "stage 9 (test)"}], "learnt: the built service")
    r = subprocess.run([OPTUM, "next", "--model", model], capture_output=True, text=True)
    check("## Findings (" in r.stdout and "first round" in r.stdout, "markdown, and 'first round' without a previous one")

if fails:
    print("FAIL:\n  " + "\n  ".join(fails))
    sys.exit(1)
print("loop back: the built service learnt, its sweep found, the round compared")
