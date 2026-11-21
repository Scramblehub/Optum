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
    subprocess.run([OPTUM, "console", mp, "--audit", log, "-o", page], check=True, capture_output=True)
    html = open(page, encoding="utf-8").read()

assert html.startswith("<!DOCTYPE html>"), "an HTML page"
assert "http://" not in html.replace("http://www.w3.org/2000/svg", "") and "https://" not in html, "nothing fetched from anywhere"
assert html.count("</script>") == 2, "the crafted label didn't add a script element"
m = re.search(r'<script id="optum-data" type="application/json">(.*?)</script>', html, re.S)
data = json.loads(m.group(1))
assert data["model"]["components"][0]["id"] == evil, "the label is data, intact"
assert data["audit"]["ok"] and data["audit"]["entries"] == 1, data["audit"]
print("optum console: self-contained page, data embedded intact, a hostile label stays data")
