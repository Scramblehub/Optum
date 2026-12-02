#!/usr/bin/env python3
"""optum monitors (docs/plans/services-for-teams.md, "Proposed monitors"): each threshold from the
evidence. Recordings where the CRM failed 4 of 100 calls and the shop's reads took 20 to 120 ms;
infer keeps each operation's durations (median, p95, max); the monitors for a generated service
calling both: the CRM's error alert at twice its recorded rate (8%), the shop's at the 1% floor (it
never failed), each system's slowness at its recorded p95; failing cases, stuck claims, the /ready
probe, the audit check and a contract check per system. Without specs the error threshold is the
1% default, said so. The Prometheus rules file holds only alerts and parses as YAML when PyYAML is
there.

    check_monitors.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
STORE = os.path.join(ROOT, "Core", "store")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
run = lambda *a: subprocess.run([OPTUM, *a], capture_output=True, text=True)  # noqa: E731


def rec(tool, i, method, path, status, ms, body=None, resp=None):
    return {"recording_version": "0.1", "tool": tool, "started": f"2026-11-20T10:{i // 60:02d}:{i % 60:02d}.000Z", "duration_ms": ms, "method": method,
            "path": path, "query": {}, "request": {"headers": {}, "body": body}, "response": {"status": status, "headers": {}, "body": resp or {"id": i}},
            "client": "glue"}


S = "3 of 3 orders"
plan = {"target": "py:sync", "case": "shop orders", "cases": 3, "questions": [], "lifecycle": ["pending", "paid"], "preconditions": [],
        "steps": [{"n": 1, "system": "crm", "operation": "POST /contacts", "label": "the contact", "access": "write",
                   "fields": [{"path": "body.email", "source": {"kind": "copy", "from": "order.email"}, "support": S}]}]}
answers = {"target": "py:sync", "service": "sync", "systems": {"shop": {"kind": "rest", "url_env": "SHOP_URL"}, "crm": {"kind": "rest", "url_env": "CRM_URL"}},
           "case_read": {"system": "shop", "path": "/orders/{}", "why": "the order"},
           "answers": {"trigger": {"event": {"path": "/e", "type": "paid", "case_id": "id", "key": "id"}, "why": "on payment"}}}

with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, "rec"))
    shop = [rec("shop", i, "GET", f"/orders/{1000 + i}", 200, 20 + i) for i in range(101)]  # 20..120 ms
    crm = [rec("crm", i, "POST", "/contacts", 500 if i % 25 == 0 else 201, 50, {"email": "x@example.com"}) for i in range(100)]  # 4 failed
    for name, rs in (("shop", shop), ("crm", crm)):
        open(os.path.join(d, "rec", name + ".jsonl"), "w").writelines(json.dumps(r) + "\n" for r in rs)
    r = run("infer", os.path.join(d, "rec"), "-o", os.path.join(d, "specs"), "-q")
    check(r.returncode == 0, f"infer: {r.stderr[-300:]}")
    sp = json.load(open(os.path.join(d, "specs", "shop.spec.json")))["operations"]
    dur = next(iter(sp.values())).get("duration_ms", {})
    check(dur == {"median": 70, "p95": 115, "max": 120}, f"infer keeps the durations: {dur}")

    pf, af, bench = os.path.join(d, "plan.json"), os.path.join(d, "answers.json"), os.path.join(d, "bench.jsonl")
    json.dump(plan, open(pf, "w"))
    json.dump(answers, open(af, "w"))
    run("audit", "init-test-bench", bench)
    h = run("generate", "--plan", pf, "--hash").stdout.strip()
    run("audit", "approve-test", bench, "--stage", "plan:py:sync", "--step", h, "--reason", "test")
    svc = os.path.join(d, "svc")
    check(run("generate", "--plan", pf, "--answers", af, "--audit", bench, "--store", STORE, "-o", svc, "--test-bench").returncode == 0, "generate")

    r = run("monitors", "--service", svc, "--specs", os.path.join(d, "specs"), "-f", "json")
    m = json.loads(r.stdout or "{}")
    check(r.returncode == 0 and m.get("status", "").startswith("proposed"), f"monitors: {r.stderr[-300:]}")
    mons = {x["name"]: x for x in m["services"][0]["monitors"]}
    ce = mons.get("sync: crm errors", {})
    check(ce.get("threshold") == "8%" and "4 of 100" in ce.get("evidence", "") and ce.get("expr", "").endswith("> 0.08"), f"the CRM: twice its recorded rate: {ce}")
    se = mons.get("sync: shop errors", {})
    check(se.get("threshold") == "1%" and "0 of 101" in se.get("evidence", ""), f"the shop never failed: the 1% floor: {se}")
    ss = mons.get("sync: shop slow", {})
    check(ss.get("threshold") == "115 ms" and ss.get("expr", "").endswith("> 0.115"), f"the shop's slowness at its p95: {ss}")
    check(mons.get("sync: crm slow", {}).get("threshold") == "50 ms", "the CRM's at its own")
    kinds = sorted({x["kind"] for x in mons.values()})
    check(kinds == ["alert", "probe", "scheduled check"], f"alerts, a probe, scheduled checks: {kinds}")
    check("sync: cases failing" in mons and "sync: claims stuck" in mons and "sync: audit chain" in mons and "sync: crm contract" in mons, f"the rest: {sorted(mons)}")

    r = run("monitors", "--service", svc, "-f", "json")
    m2 = {x["name"]: x for x in json.loads(r.stdout)["services"][0]["monitors"]}
    check("no recorded calls" in m2["sync: crm errors"]["evidence"] and "sync: crm slow" not in m2, "without specs: the default, said so; no slowness guessed")

    prom = run("monitors", "--service", svc, "--specs", os.path.join(d, "specs"), "-f", "prometheus").stdout
    check(prom.count("- alert:") == 6 and "probe" not in prom.split("groups:")[1], f"the rules file: alerts only: {prom.count('- alert:')}")
    try:
        import yaml
        y = yaml.safe_load(prom)
        check(y["groups"][0]["name"] == "optum-sync" and len(y["groups"][0]["rules"]) == 6, "the rules file parses")
    except ImportError:
        pass

print("monitors: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
