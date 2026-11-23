#!/usr/bin/env python3
"""The company answers file and offline steps (docs/answers.md), on a made-up fab shop:

- CAD releases parts; quality control inspects them about two days later (fabrication happens in
  between, off the software), joined by the part number. optum bridges proposes it.
- An automation that copies orders into accounting within seconds is software, not an offline step:
  not proposed.
- Declared in the answers file, the fabrication step is checked against the recordings; an answers
  file with an unknown source, or a step without its key, is refused.

    check_answers.py OPTUM_BINARY"""
import datetime
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
T0 = datetime.datetime(2026, 11, 2, 8, 0, tzinfo=datetime.timezone.utc)


def rec(tool, at, method, path, body, resp, client):
    return {"recording_version": "0.1", "tool": tool, "started": at.strftime("%Y-%m-%dT%H:%M:%S.000Z"), "duration_ms": 5,
            "method": method, "path": path, "query": {}, "request": {"headers": {}, "body": body},
            "response": {"status": 200, "headers": {}, "body": resp}, "client": client}


with tempfile.TemporaryDirectory() as d:
    recs = {"cad": [], "qc": [], "shop": [], "accounting": []}
    for i in range(5):
        t = T0 + datetime.timedelta(hours=7 * i)
        part, rid = f"P-10{i + 17}", 501 + i
        recs["cad"].append(rec("cad", t, "POST", "/api/releases", {"part_number": part, "rev": "B"}, {"id": rid}, "designer"))
        recs["cad"].append(rec("cad", t + datetime.timedelta(minutes=30), "PUT", f"/api/releases/{rid}", {"status": "released"},
                               {"id": rid, "status": "released"}, "designer"))
        later = t + datetime.timedelta(minutes=30, hours=40 + 4 * i)  # fabrication: 40 to 56 hours
        recs["qc"].append(rec("qc", later, "POST", "/api/inspections", {"part_number": part, "result": "pending"}, {"id": 9001 + i}, "inspector"))
    recs["qc"].append(rec("qc", T0 + datetime.timedelta(days=3), "POST", "/api/inspections", {"part_number": "P-9999", "result": "pending"},
                          {"id": 9100}, "inspector"))  # a part CAD never released here
    for i in range(4):  # software: copied within two seconds
        t = T0 + datetime.timedelta(hours=3 * i)
        recs["shop"].append(rec("shop", t, "POST", "/orders", {"order_ref": f"ORD-77{i}", "status": "pending",
                                                              "channel": "wholesale" if i == 0 else "web"}, {"id": 70 + i}, "driver"))
        recs["accounting"].append(rec("accounting", t + datetime.timedelta(seconds=2), "POST", "/moves", {"order_ref": f"ORD-77{i}"},
                                      {"id": 300 + i}, "automation"))
    os.makedirs(os.path.join(d, "rec"))
    for tool, lines in recs.items():
        with open(os.path.join(d, "rec", f"{tool}.jsonl"), "w") as f:
            f.writelines(json.dumps(x) + "\n" for x in lines)

    r = subprocess.run([OPTUM, "bridges", "--recordings", os.path.join(d, "rec"), "-f", "json"], capture_output=True, text=True)
    check(r.returncode == 0, f"optum bridges failed: {r.stderr[-300:]}")
    b = json.loads(r.stdout or "{}")
    cands = b.get("candidates", [])
    check(len(cands) == 1, f"one candidate (CAD releases to QC inspections), got {[(c['from'], c['to']) for c in cands]}")
    if cands:
        c = cands[0]
        check((c["from"]["system"], c["from"]["resource"], c["from"]["field"], c["to"]["system"], c["to"]["resource"], c["to"]["field"]) ==
              ("cad", "releases", "part_number", "qc", "inspections", "part_number"), f"joined by the part number: {c}")
        check(c["pairs"] == 5 and c["share_of_later_joined"] == 83.3, f"5 of 6 inspections joined: {c}")
        check(c["gap"]["median_seconds"] == 48 * 3600 and c["gap"]["median"] == "2 days", f"fabrication takes 48 h (median): {c['gap']}")
        check(c["status"].startswith("proposed"), "a proposal until a person declares it")

    answers = {"answers_version": "0.1",
               "interviews": [{"id": "i1", "who": "QC lead", "when": "2026-11-20",
                               "answers": [{"q": "What happens between a CAD release and inspection?",
                                            "a": "The shop floor fabricates it; QC gets the part number on the traveller.",
                                            "topics": ["offline", "fabrication"]}]}],
               "facts": [{"id": "f1", "kind": "seasonal", "fact": "volume doubles in March", "source": "i1"}],
               "workflow_edits": [
                   {"id": "o1", "op": "bridge", "name": "fabrication", "from": {"system": "cad", "resource": "releases"},
                    "to": {"system": "qc", "resource": "inspections"}, "key": {"from": "part_number", "to": "part_number"},
                    "typical": "about 2 days", "source": "i1", "marked_by": "Optum engineer", "status": "confirmed"},
                   {"id": "o2", "op": "bridge", "name": "order copy", "from": {"system": "shop", "resource": "orders"},
                    "to": {"system": "accounting", "resource": "moves"}, "key": {"from": "order_ref", "to": "order_ref"}, "source": "i1"},
                   {"id": "o3", "op": "divide", "name": "orders by channel", "workflow": {"system": "shop", "resource": "orders"},
                    "by": {"field": "channel"}, "parts": [{"name": "web", "values": ["web"]}, {"name": "wholesale", "values": ["wholesale"]}],
                    "source": "i1"},
                   {"id": "o4", "op": "merge", "name": "an order, wherever it's taken",
                    "workflows": [{"system": "shop", "resource": "orders"}, {"system": "phone", "resource": "orders"}], "source": "i1"}]}
    path = os.path.join(d, "answers.json")
    json.dump(answers, open(path, "w"))
    r = subprocess.run([OPTUM, "answers", path], capture_output=True, text=True)
    check(r.returncode == 0 and "4 workflow edits" in r.stdout, f"a valid answers file: {r.stdout} {r.stderr}")
    r = subprocess.run([OPTUM, "bridges", "--recordings", os.path.join(d, "rec"), "--answers", path, "-f", "json"], capture_output=True, text=True)
    b = json.loads(r.stdout or "{}")
    ed = {e["id"]: e for e in b.get("edits", [])}
    check(ed.get("o1", {}).get("status", "").startswith("confirmed: 5 cases"), f"the fabrication bridge, confirmed and seen: {ed.get('o1')}")
    check("join, not a bridge" in ed.get("o2", {}).get("warning", ""), f"a 'bridge' 2 s apart is software: a join: {ed.get('o2')}")
    check(ed.get("o3", {}).get("parts") == {"web": 3, "wholesale": 1} and ed["o3"]["in_no_part"] == 0, f"divide by channel: {ed.get('o3')}")
    check("has no records" in ed.get("o4", {}).get("warning", ""), f"a merge with a workflow not seen is flagged: {ed.get('o4')}")
    check(b["candidates"] and b["candidates"][0]["status"].startswith("in the answers file"), "the candidate is marked as in the file")
    md = subprocess.run([OPTUM, "bridges", "--recordings", os.path.join(d, "rec"), "--answers", path], capture_output=True, text=True).stdout
    check("bridge o1: fabrication" in md and "2 days" in md and "join, not a bridge" in md, "the markdown names the step and its time")

    bad = json.loads(json.dumps(answers))
    bad["facts"][0]["source"] = "i9"
    del bad["workflow_edits"][0]["key"]
    bad["workflow_edits"][2]["parts"][1]["values"] = ["web"]
    bad["interviews"][0]["who"] = "ann@example.org"
    json.dump(bad, open(path, "w"))
    r = subprocess.run([OPTUM, "answers", path], capture_output=True, text=True)
    check(r.returncode != 0 and "i9" in r.stderr and "key" in r.stderr and "in two parts" in r.stderr,
          f"unknown source, missing key and a value in two parts refused: {r.stderr}")

if fails:
    print("FAIL:\n  " + "\n  ".join(fails))
    sys.exit(1)
print("answers: the fab shop's offline step found, declared and checked; software links not proposed; bad answers refused")
