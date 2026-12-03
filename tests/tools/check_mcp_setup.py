#!/usr/bin/env python3
"""optum mcp setup (docs/answers.md): the set-up session's MCP server, driven as a client would, over
stdio. initialize, tools/list (bridge, join, divide, merge, preview); a bridge proposed with its
source is written to the answers file as proposed (never confirmed) and answered with its evidence
in the recordings; one without a known source is refused and nothing is written; preview shows the
candidate and the edit; every call is in the audit chain, which verifies; and the model applies the
edit only once a person confirms it.

    check_mcp_setup.py OPTUM_BINARY"""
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


def rec(tool, minutes, method, path, body, resp):
    at = (T0 + datetime.timedelta(minutes=minutes)).strftime("%Y-%m-%dT%H:%M:%S.000Z")
    return {"recording_version": "0.1", "tool": tool, "started": at, "duration_ms": 5, "method": method, "path": path, "query": {},
            "request": {"headers": {}, "body": body}, "response": {"status": 200, "headers": {}, "body": resp}, "client": tool + "_user"}


rs = {"cad": [], "qc": []}
for i in range(1, 5):
    t = i * 30
    rs["cad"].append(rec("cad", t, "POST", "/parts", {"part_number": f"PN-{1000 + i}", "status": "draft"}, {"id": i}))
    rs["cad"].append(rec("cad", t + 5, "PUT", f"/parts/{i}", {"status": "released"}, {"id": i}))
    rs["qc"].append(rec("qc", t + 2880, "POST", "/inspections", {"part_number": f"PN-{1000 + i}", "status": "open"}, {"id": 50 + i}))
    rs["qc"].append(rec("qc", t + 2900, "PUT", f"/inspections/{50 + i}", {"status": "passed"}, {"id": 50 + i}))

with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, "rec"))
    for tool, lines in rs.items():
        open(os.path.join(d, "rec", f"{tool}.jsonl"), "w").writelines(json.dumps(x) + "\n" for x in lines)
    answers, audit = os.path.join(d, "answers.json"), os.path.join(d, "audit.jsonl")
    json.dump({"answers_version": "0.1", "interviews": [{"id": "i1", "who": "operations lead", "when": "2026-11-20",
                                                         "answers": [{"q": "after release?", "a": "fabrication, about 2 days, then QC"}]}],
               "facts": [], "workflow_edits": []}, open(answers, "w"))
    wf = lambda s, r: {"system": s, "resource": r}  # noqa: E731
    bridge = {"from": wf("cad", "parts"), "to": wf("qc", "inspections"), "key": {"from": "part_number", "to": "part_number"},
              "typical": "about 2 days", "source": "i1", "marked_by": "Optum engineer", "name": "make a part"}
    msgs = [
        {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "t"}}},
        {"jsonrpc": "2.0", "method": "notifications/initialized"},
        {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
        {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "bridge", "arguments": bridge}},
        {"jsonrpc": "2.0", "id": 4, "method": "tools/call", "params": {"name": "join", "arguments": dict(bridge, source="i9")}},
        {"jsonrpc": "2.0", "id": 5, "method": "tools/call", "params": {"name": "preview", "arguments": {}}},
        {"jsonrpc": "2.0", "id": 6, "method": "tools/call", "params": {"name": "confirm", "arguments": {}}},
        {"jsonrpc": "2.0", "id": 7, "method": "nope"},
    ]
    p = subprocess.run([OPTUM, "mcp", "setup", "--answers", answers, "--recordings", os.path.join(d, "rec"), "--audit", audit, "--as", "Optum engineer"],
                       input="".join(json.dumps(m) + "\n" for m in msgs) + "not json\n", capture_output=True, text=True, timeout=60)
    check(p.returncode == 0, f"the server ends when stdin closes: {p.returncode} {p.stderr[-300:]}")
    out = [json.loads(line) for line in p.stdout.splitlines() if line.strip()]
    by = {m.get("id"): m for m in out}
    check(len(out) == 8, f"one answer per request, none for the notification (and one for the bad line): {len(out)}")
    check(by.get(1, {}).get("result", {}).get("serverInfo", {}).get("name") == "optum-setup", f"initialize: {by.get(1)}")
    names = sorted(t["name"] for t in by.get(2, {}).get("result", {}).get("tools", []))
    check(names == ["bridge", "divide", "join", "merge", "preview"], f"the tools: {names}")
    r3 = by.get(3, {}).get("result", {})
    ev = json.loads(r3.get("content", [{}])[0].get("text", "{}")) if not r3.get("isError") else {}
    check(ev.get("pairs") == 4 and "gap" in ev, f"the bridge answered with its evidence: {r3}")
    r4 = by.get(4, {}).get("result", {})
    check(r4.get("isError") and "isn't an interview" in r4.get("content", [{}])[0].get("text", ""), f"an unknown source is refused: {r4}")
    a = json.load(open(answers))
    edits = a["workflow_edits"]
    check(len(edits) == 1 and edits[0]["op"] == "bridge" and edits[0]["status"] == "proposed" and edits[0]["source"] == "i1",
          f"one edit written, proposed, with its source: {edits}")
    pv = json.loads(by.get(5, {}).get("result", {}).get("content", [{}])[0].get("text", "{}"))
    check(len(pv.get("candidates", [])) == 1 and pv.get("edits", [{}])[0].get("confirmed") is False, f"preview: the candidate and the proposed edit: {pv}")
    check(by.get(6, {}).get("error", {}).get("code") == -32602, "there is no confirm tool: a person confirms")
    check(by.get(7, {}).get("error", {}).get("code") == -32601, "an unknown method is an error")
    check(any(m.get("error", {}).get("code") == -32700 for m in out), "a line that isn't JSON is answered with a parse error")

    v = subprocess.run([OPTUM, "audit", "verify", audit], capture_output=True, text=True)
    lines = [json.loads(x) for x in open(audit)]
    check(v.returncode == 0 and len(lines) == 6, f"three tool calls, each an intent and an outcome, in the audit chain, which verifies: {len(lines)} {v.stdout}{v.stderr}")
    check(all(x.get("actor") == "Optum engineer" for x in lines), "each entry names who the session is for")

    os.makedirs(os.path.join(d, "code"))
    open(os.path.join(d, "code", "glue.py"), "w").write("pass\n")
    json.dump({"systems": {"cad": {"hosts": ["cad:80"], "terms": {"observe": "allowed"}}, "qc": {"hosts": ["qc:80"], "terms": {"observe": "allowed"}}}}, open(os.path.join(d, "dep.json"), "w"))
    model = [OPTUM, "model", os.path.join(d, "code"), "--recordings", os.path.join(d, "rec"), "--deployment", os.path.join(d, "dep.json"),
             "--answers", answers, "-f", "json"]
    m = json.loads(subprocess.run(model, capture_output=True, text=True).stdout)
    check(not any(x["op"] == "bridge" for x in m["processes"]["processes"]), "proposed: the model doesn't apply it")
    a["workflow_edits"][0]["status"] = "confirmed"
    json.dump(a, open(answers, "w"))
    m = json.loads(subprocess.run(model, capture_output=True, text=True).stdout)
    check(any(x["op"] == "bridge" and x["cases"] == 4 for x in m["processes"]["processes"]), "confirmed by a person: applied")

print("mcp setup: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
