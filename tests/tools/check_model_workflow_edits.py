#!/usr/bin/env python3
"""optum model --answers (docs/answers.md): the processes as the company says they are. Each kind of
case is a process until a confirmed workflow edit says otherwise:
- a bridge makes one process of CAD releases and QC inspections, with fabrication as a step off the
  software between (its typical time, and the gap measured);
- a divide makes web and wholesale orders two processes, each derived from its own cases;
- a merge makes phone orders (CRM) and counter sales (POS) one process;
- a proposed edit isn't applied, nor one taking a workflow another edit already took;
- facts appear as declared.

    check_model_workflow_edits.py OPTUM_BINARY"""
import datetime
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
T0 = datetime.datetime(2026, 11, 2, 8, 0, 0)


def rec(tool, minutes, method, path, body, resp, client):
    at = (T0 + datetime.timedelta(minutes=minutes)).strftime("%Y-%m-%dT%H:%M:%S.000Z")
    return {"recording_version": "0.1", "tool": tool, "started": at, "duration_ms": 5, "method": method, "path": path, "query": {},
            "request": {"headers": {}, "body": body}, "response": {"status": 200, "headers": {}, "body": resp}, "client": client}


rs = {"cad": [], "qc": [], "shop": [], "crm": [], "pos": []}
for i in range(1, 5):  # 4 parts released in CAD; each inspected in QC two days later (fabrication between)
    t = i * 30
    rs["cad"].append(rec("cad", t, "POST", "/parts", {"part_number": f"PN-{1000 + i}", "status": "draft"}, {"id": i}, "designer"))
    rs["cad"].append(rec("cad", t + 5, "PUT", f"/parts/{i}", {"status": "released"}, {"id": i}, "designer"))
    t2 = t + 2 * 24 * 60
    rs["qc"].append(rec("qc", t2, "POST", "/inspections", {"part_number": f"PN-{1000 + i}", "status": "open"}, {"id": 50 + i}, "inspector"))
    rs["qc"].append(rec("qc", t2 + 20, "PUT", f"/inspections/{50 + i}", {"status": "passed"}, {"id": 50 + i}, "inspector"))
for i in range(1, 9):  # 8 shop orders: 5 web (paid, shipped), 3 wholesale (approved, invoiced, shipped)
    t = 10 + i * 40
    web = i <= 5
    rs["shop"].append(rec("shop", t, "POST", "/orders", {"channel": "web" if web else "wholesale", "status": "pending"}, {"id": i}, "storefront"))
    for k, st in enumerate(["paid", "shipped"] if web else ["approved", "invoiced", "shipped"]):
        rs["shop"].append(rec("shop", t + 2 + k, "PUT", f"/orders/{i}", {"status": st}, {"id": i}, "storefront" if web else "sales_desk"))
for i in range(1, 4):  # phone orders in the CRM, counter sales in the POS
    rs["crm"].append(rec("crm", 500 + i * 10, "POST", "/orders", {"status": "new"}, {"id": 200 + i}, "phone"))
    rs["crm"].append(rec("crm", 501 + i * 10, "PUT", f"/orders/{200 + i}", {"status": "done"}, {"id": 200 + i}, "phone"))
    rs["pos"].append(rec("pos", 505 + i * 10, "POST", "/sales", {"status": "open"}, {"id": 300 + i}, "till"))
    rs["pos"].append(rec("pos", 506 + i * 10, "PUT", f"/sales/{300 + i}", {"status": "closed"}, {"id": 300 + i}, "till"))

answers = {
    "answers_version": "0.1",
    "interviews": [{"id": "i1", "who": "operations lead", "when": "2026-11-20", "answers": [{"q": "what happens after release?", "a": "fabrication, then QC"}]}],
    "facts": [{"id": "f1", "kind": "seasonal", "fact": "wholesale orders triple in March", "source": "i1"}],
    "workflow_edits": [
        {"id": "e1", "op": "bridge", "from": {"system": "cad", "resource": "parts"}, "to": {"system": "qc", "resource": "inspections"},
         "key": {"from": "part_number", "to": "part_number"}, "typical": "about 2 days", "name": "make a part", "source": "i1",
         "marked_by": "Optum engineer", "status": "confirmed"},
        {"id": "e2", "op": "divide", "workflow": {"system": "shop", "resource": "orders"}, "by": {"field": "channel"},
         "parts": [{"name": "web orders", "values": ["web"]}, {"name": "wholesale orders", "values": ["wholesale"]}],
         "source": "i1", "status": "confirmed"},
        {"id": "e3", "op": "merge", "workflows": [{"system": "crm", "resource": "orders"}, {"system": "pos", "resource": "sales"}],
         "name": "sell in person", "source": "i1", "status": "confirmed"},
        {"id": "e4", "op": "merge", "workflows": [{"system": "shop", "resource": "orders"}, {"system": "crm", "resource": "orders"}],
         "name": "all orders", "source": "i1", "status": "confirmed"},
        {"id": "e5", "op": "join", "from": {"system": "crm", "resource": "orders"}, "to": {"system": "pos", "resource": "sales"},
         "key": {"from": "id", "to": "id"}, "source": "i1", "status": "proposed"},
    ]}

with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, "rec"))
    for tool, lines in rs.items():
        open(os.path.join(d, "rec", f"{tool}.jsonl"), "w").writelines(json.dumps(x) + "\n" for x in lines)
    os.makedirs(os.path.join(d, "code"))
    open(os.path.join(d, "code", "glue.py"), "w").write("def run():\n    pass\n")
    json.dump({"systems": {s: {"hosts": [f"{s}:80"], "terms": {"observe": "allowed"}} for s in rs}}, open(os.path.join(d, "dep.json"), "w"))
    json.dump(answers, open(os.path.join(d, "answers.json"), "w"))
    base = [OPTUM, "model", os.path.join(d, "code"), "--recordings", os.path.join(d, "rec"), "--deployment", os.path.join(d, "dep.json")]
    r = subprocess.run(base + ["-f", "json"], capture_output=True, text=True)
    check(r.returncode == 0 and "processes" not in json.loads(r.stdout or "{}"), "without --answers, no processes section")
    r = subprocess.run(base + ["--answers", os.path.join(d, "answers.json"), "-f", "json"], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"optum model: {r.stderr[-400:]}")
    pr = json.loads(r.stdout)["processes"]
    ps = {p["name"]: p for p in pr["processes"]}

    b = ps.get("make a part", {})
    check(b.get("op") == "bridge" and b.get("cases") == 4, f"the bridge: one process, 4 parts made: {b}")
    steps = b.get("steps", [])
    off = [s for s in steps if s.startswith("off the software")]
    check(len(off) == 1 and "about 2 days" in off[0] and "measured median" in off[0], f"fabrication, off the software, typical and measured: {steps}")
    check(steps and "released" in steps[steps.index(off[0]) - 1] and "passed" in steps[-1], f"CAD's steps, then off, then QC's: {steps}")
    check("cad parts" not in ps and "qc inspections" not in ps, f"the two workflows are one now: {sorted(ps)}")

    web, wh = ps.get("web orders", {}), ps.get("wholesale orders", {})
    check(web.get("cases") == 5 and wh.get("cases") == 3, f"the divide's parts, from their own cases: web {web.get('cases')}, wholesale {wh.get('cases')}")
    check(any("approved" in s for s in wh.get("steps", [])) and not any("approved" in s for s in web.get("steps", [])),
          f"each part its own path: web {web.get('steps')}, wholesale {wh.get('steps')}")
    check("shop orders" not in ps, "the divided workflow isn't listed whole")

    m = ps.get("sell in person", {})
    check(m.get("op") == "merge" and m.get("cases") == 6 and len(m.get("places", [])) == 2, f"the merge: 6 cases in two places: {m}")

    na = {n["id"]: n["why"] for n in pr["not_applied"]}
    check("already in edit e2" in na.get("e4", ""), f"an edit taking a workflow another took isn't applied: {na}")
    check("proposed" in na.get("e5", ""), f"a proposed edit isn't applied: {na}")
    check(pr["facts"] and pr["facts"][0]["basis"] == "declared", f"facts as declared: {pr['facts']}")

    md = subprocess.run(base + ["--answers", os.path.join(d, "answers.json"), "-f", "md"], capture_output=True, text=True).stdout
    check("## Processes" in md and "**make a part** (bridge, edit e1, from i1)" in md, "the report lists the processes")
    check("wholesale orders triple in March" in md, "and the declared facts")

    bad = dict(answers, workflow_edits=[{"id": "x", "op": "bridge", "status": "confirmed", "source": "i1"}])
    json.dump(bad, open(os.path.join(d, "bad.json"), "w"))
    r = subprocess.run(base + ["--answers", os.path.join(d, "bad.json"), "-f", "json"], capture_output=True, text=True)
    check(r.returncode != 0 and "needs a system" in r.stderr, f"an invalid answers file is refused: {r.stderr[-200:]}")

print("model workflow edits: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
