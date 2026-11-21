#!/usr/bin/env python3
"""optum console: one self-contained page with the model, stage and audit log embedded as JSON
that parses back to what went in; a label crafted to close the script element stays data.

    check_console.py OPTUM_BINARY"""
import json
import os
import re
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
evil = "</script><script>alert(1)</script><!--"
model = {"model_version": "0.1", "source": "x", "window": ["a", "b"], "systems": [], "capabilities": [],
         "workflows": {}, "components": [{"id": evil, "frontend": "py", "trigger": "t", "calls_seen": 0,
                                         "operations": [], "dependents": [], "inputs": [], "capabilities": [],
                                         "replaceability": {"class": "unknown", "reason": evil, "confidence": "none"}}]}
with tempfile.TemporaryDirectory() as d:
    mp, page = os.path.join(d, "model.json"), os.path.join(d, "console.html")
    json.dump(model, open(mp, "w"))
    log = os.path.join(d, "audit.jsonl")
    subprocess.run([OPTUM, "audit", "append", log, "--actor", "t", "--action", "shadow", "--subject", "stage1"],
                   check=True, capture_output=True)
    cost = os.path.join(d, "cost.json")
    json.dump({"stage": "s", "currency": "GBP", "decision": "keep", "why": "w", "lines": [], "monthly": {}, "yearly": {}, "one_time": {},
               "break_even_months": -1, "flips_if": [], "firmness": "illustrative: x"}, open(cost, "w"))
    replay = os.path.join(d, "replay.json")
    json.dump({"target": "t", "case": "c", "summary": {"cases": 1, "equivalent": 1, "differs": 0, "not_covered": 0, "coverage": 100.0},
               "meaning": "m", "cases": []}, open(replay, "w"))
    gen = os.path.join(d, "gen")
    os.makedirs(gen)
    json.dump({"target": "t", "steps": [], "questions": [], "cases": 1, "case": "c", "cases_on_main_path": 1}, open(os.path.join(gen, "plan.json"), "w"))
    open(os.path.join(gen, "service.py"), "w").write("# Plan: abc123 (1 c of evidence), approved by test bench approver 1 and test bench approver 2 (audit: x)\n"
                                                    "# !! TEST BENCH: approved by the test bench's automated approver\nimport os\n")
    subprocess.run([OPTUM, "console", mp, "--audit", log, "--cost", cost, "--replay", replay, "--generated", gen, "-o", page],
                   check=True, capture_output=True)
    html = open(page, encoding="utf-8").read()

assert html.startswith("<!DOCTYPE html>"), "an HTML page"
assert "http://" not in html.replace("http://www.w3.org/2000/svg", "") and "https://" not in html, "nothing fetched from anywhere"
assert html.count("</script>") == 2, "the crafted label didn't add a script element"
m = re.search(r'<script id="optum-data" type="application/json">(.*?)</script>', html, re.S)
data = json.loads(m.group(1))
assert data["model"]["components"][0]["id"] == evil, "the label is data, intact"
assert data["audit"]["ok"] and data["audit"]["entries"] == 1, data["audit"]
assert data["cost"]["decision"] == "keep" and data["replays"][0]["summary"]["equivalent"] == 1, "the business case and the proof embedded"
r = data["replacements"][0]
assert r["hash"] == "abc123" and r["test_bench"] is True and r["approved_by"][0] == "test bench approver 1", r
assert isinstance(data["generated"], str), "the page's own timestamp is still a string"
print("optum console: self-contained page, data embedded intact, a hostile label stays data")
