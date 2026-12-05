#!/usr/bin/env python3
"""optum replay on the plan fixture: a service generated from the fixture's plan replays its four
orders equivalent to what the n8n flow did; a one-word change to it is caught with the field that
differs; and an order whose read the recordings can't answer is "not covered", not passed. The runner's
answer goes in a private folder of its own, gone afterwards, even when the answer is broken.

    check_replay.py OPTUM_BINARY PYTHON"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

OPTUM, PY = sys.argv[1], sys.argv[2]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
FIX = os.path.join(ROOT, "tests", "fixtures", "plan")
DEP = os.path.join(ROOT, "testco", "deployment.json")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
run = lambda *a: subprocess.run([OPTUM, *a], capture_output=True, text=True)  # noqa: E731
with tempfile.TemporaryDirectory() as d:
    model, plan, bench, mirror, svc = (os.path.join(d, x) for x in ("model.json", "plan.json", "bench.jsonl", "mirror.json", "svc"))
    subprocess.run([OPTUM, "model", os.path.join(ROOT, "testco", "company"), "--adapter",
                    f"{PY} {os.path.join(ROOT, 'Core', 'adapters', 'n8n', 'optum_n8n.py')}", "--recordings", os.path.join(FIX, "recordings"),
                    "--n8n", os.path.join(ROOT, "testco", "company", "n8n"), "--deployment", DEP, "-f", "json", "-o", model],
                   check=True, capture_output=True)
    subprocess.run([OPTUM, "plan-service", "--model", model, "--recordings", os.path.join(FIX, "recordings"), "--deployment", DEP,
                    "--target", "n8n:orders-to-accounting", "-f", "json", "-o", plan], check=True, capture_output=True)
    h = run("generate", "--plan", plan, "--hash").stdout.strip()
    run("audit", "init-test-bench", bench)
    run("audit", "approve-test", bench, "--stage", "plan:n8n:orders-to-accounting", "--step", h, "--reason", "replay test")
    g = run("generate", "--plan", plan, "--answers", os.path.join(ROOT, "testco", "stages", "stage1-answers.json"), "--audit", bench,
            "--store", os.path.join(ROOT, "Core", "store"), "-o", svc, "--test-bench")
    check(g.returncode == 0, f"generated: {g.stderr}")
    p = run("replay", "prepare", "--model", model, "--recordings", os.path.join(FIX, "recordings"), "--deployment", DEP,
            "--target", "n8n:orders-to-accounting", "-o", mirror)
    check(p.returncode == 0, f"mirror prepared: {p.stderr}")
    # W5: --plan takes the plan's target and case kind; the same mirror, and a contrary --case refused.
    m2 = os.path.join(d, "mirror2.json")
    p2 = run("replay", "prepare", "--model", model, "--recordings", os.path.join(FIX, "recordings"), "--deployment", DEP, "--plan", plan, "-o", m2)
    check(p2.returncode == 0 and json.load(open(m2)) == json.load(open(mirror)), f"--plan alone: the same mirror: {p2.stderr}")
    p3 = run("replay", "prepare", "--model", model, "--recordings", os.path.join(FIX, "recordings"), "--deployment", DEP, "--plan", plan,
             "--case", "crm contacts")
    check(p3.returncode != 0 and "plan's unit of work" in p3.stderr, f"a --case against the plan's refused: {p3.returncode} {p3.stderr}")
    p4 = run("replay", "prepare", "--model", model, "--recordings", os.path.join(FIX, "recordings"), "--deployment", DEP, "--plan", plan,
             "--target", "py:something_else")
    check(p4.returncode != 0 and "isn't the plan's" in p4.stderr, f"a target against the plan's refused: {p4.returncode} {p4.stderr}")
    # The fixture records no tax search (the n8n flow used a fixed id); the answer looks the tax up by
    # name, so the mirror needs that read, as recorded from the system (a client looked it up).
    m = json.load(open(mirror))
    m["reads"].append({"t": 0, "system": "accounting", "op": "rpc account.tax.search", "label": "rpc account.tax.search", "path": "/jsonrpc",
                       "rpc": True, "values": [[[["name", "=", "VAT 20% (incl.)"], ["type_tax_use", "=", "sale"]]], {}], "result": [3]})
    json.dump(m, open(mirror, "w"))
    r = run("replay", "run", "--service", svc, "--mirror", mirror, "--python", PY, "-f", "json")
    rep = json.loads(r.stdout)
    check(r.returncode == 0 and rep["summary"]["equivalent"] == 4 and rep["summary"]["coverage"] == 100.0,
          f"4 of 4 orders equivalent at full coverage: {rep['summary']}")
    check(all(c["writes"] == 3 for c in rep["cases"]), "three writes compared per order")
    # A one-word change is caught, with the field.
    mut = os.path.join(d, "mutant")
    shutil.copytree(svc, mut)
    sp = os.path.join(mut, "service.py")
    text = open(sp).read()  # read before opening for writing (which empties the file)
    open(sp, "w").write(text.replace('"move_type": "out_invoice"', '"move_type": "out_refund"'))
    r = run("replay", "run", "--service", mut, "--mirror", mirror, "--python", PY, "-f", "json")
    rep = json.loads(r.stdout)
    check(r.returncode == 1 and rep["summary"]["differs"] == 4 and "move_type" in rep["cases"][0]["why"], f"the change caught: {rep['cases'][0]}")
    # A read the recordings can't answer: not covered, never passed.
    m["reads"] = [x for x in m["reads"] if not (x["op"] == "rpc res.partner.search" and "ben@" in json.dumps(x["values"]))]
    json.dump(m, open(mirror, "w"))
    rep = json.loads(run("replay", "run", "--service", svc, "--mirror", mirror, "--python", PY, "-f", "json").stdout)
    nc = [c for c in rep["cases"] if c["verdict"] == "not covered"]
    check(len(nc) == 1 and nc[0]["case"] == "42" and rep["summary"]["coverage"] == 75.0, f"order 42 not covered, coverage 75%: {rep['summary']}")
    # Where the runner writes: a stand-in python notes the folder it's given and answers with garbage.
    tmp, note = os.path.join(d, "tmp"), os.path.join(d, "note.json")
    os.makedirs(tmp)
    fake = os.path.join(d, "fake-python")
    open(fake, "w").write(f"#!{sys.executable}\nimport json, os, sys\np = sys.argv[-1]\n"
                          f"json.dump([p, os.stat(os.path.dirname(p)).st_mode & 0o777], open({note!r}, 'w'))\nopen(p, 'w').write('not json')\n")
    os.chmod(fake, 0o755)
    r = subprocess.run([OPTUM, "replay", "run", "--service", svc, "--mirror", mirror, "--python", fake, "-f", "json"],
                       capture_output=True, text=True, env=dict(os.environ, TMPDIR=tmp))
    where, mode = json.load(open(note)) if os.path.exists(note) else ("", 0)
    check(r.returncode != 0 and "isn't JSON" in r.stderr, f"a broken answer: refused, said so: {r.returncode} {r.stderr[-200:]}")
    check(os.path.dirname(os.path.dirname(where)) == tmp and mode == 0o700, f"the answer in a private folder of its own: {where} {oct(mode)}")
    check(os.listdir(tmp) == [], f"nothing left behind after the failure: {os.listdir(tmp)}")
    r = run("replay", "run", "--service", svc, "--mirror", mirror, "--python", PY, "-f", "json")
    check(r.returncode in (0, 1) and json.loads(r.stdout).get("summary"), f"a replay still runs after: {r.stderr[-200:]}")
if fails:
    sys.exit("FAIL:\n  " + "\n  ".join(fails))
print("optum replay: equivalent where it is, a one-word change caught, an unanswerable read not covered")
