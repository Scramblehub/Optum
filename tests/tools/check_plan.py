#!/usr/bin/env python3
"""optum plan-service against its answer key (tests/fixtures/plan/expected.json): the steps, every
field's source as the hand-written stage-1 service has it, the questions it must ask (the hard-coded
tax id, a customer search that finds nothing, the trigger), and the same plan from pseudonymised
recordings.

    check_plan.py OPTUM_BINARY PYTHON"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM, PY = sys.argv[1], sys.argv[2]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
FIX = os.path.join(ROOT, "tests", "fixtures", "plan")
key = json.load(open(os.path.join(FIX, "expected.json")))
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731


def plan_for(recordings, d, name):
    model = os.path.join(d, name + ".model.json")
    subprocess.run([OPTUM, "model", os.path.join(ROOT, "testco", "company"), "--adapter",
                    f"{PY} {os.path.join(ROOT, 'Core', 'adapters', 'n8n', 'optum_n8n.py')}", "--recordings", recordings,
                    "--n8n", os.path.join(ROOT, "testco", "company", "n8n"), "--deployment",
                    os.path.join(ROOT, "testco", "deployment.json"), "-f", "json", "-o", model], check=True, capture_output=True)
    out = subprocess.run([OPTUM, "plan-service", "--model", model, "--recordings", recordings, "--deployment",
                          os.path.join(ROOT, "testco", "deployment.json"), "--target", key["target"], "-f", "json"],
                         check=True, capture_output=True, text=True)
    return json.loads(out.stdout)


with tempfile.TemporaryDirectory() as d:
    plan = plan_for(os.path.join(FIX, "recordings"), d, "clear")
    # The capability: the webhook and the n8n flow planned as one service, steps named by what they do.
    cap = json.loads(subprocess.run([OPTUM, "plan-service", "--model", os.path.join(d, "clear.model.json"), "--recordings",
                                     os.path.join(FIX, "recordings"), "--deployment", os.path.join(ROOT, "testco", "deployment.json"),
                                     "--capability", "orders lifecycle", "-f", "json"], check=True, capture_output=True, text=True).stdout)
    # The same recordings, pseudonymised as the recorder writes them at a real company.
    sys.path.insert(0, os.path.join(ROOT, "testco", "observe"))
    from record import Pseudonymiser
    P = Pseudonymiser(b"plan-test-key-0123456789abcdef01")
    pdir = os.path.join(d, "pseudo")
    os.makedirs(pdir)
    for f in os.listdir(os.path.join(FIX, "recordings")):
        with open(os.path.join(FIX, "recordings", f)) as src, open(os.path.join(pdir, f), "w") as dst:
            for line in src:
                r = json.loads(line)
                r["request"]["body"], r["response"]["body"] = P.apply(r["request"]["body"]), P.apply(r["response"]["body"])
                dst.write(json.dumps(r) + "\n")
    pseudo = plan_for(pdir, d, "pseudo")

check(cap["target"] == "capability:orders lifecycle" and "js:payments_webhook.js" in cap["replaces"] and
      [s["label"] for s in cap["steps"]] == ["PUT /wp-json/wc/v3/orders/{} (status processing)"] + key["steps"] and
      cap["preconditions"][0]["value"] == "pending",
      f"the capability plan: the webhook's step, then the flow's, from a pending order: {[s['label'] for s in cap['steps']]}")
check(plan["cases"] == 4 and plan["cases_on_main_path"] == 4, f"4 orders, all on the main path: {plan['cases']}, {plan['cases_on_main_path']}")
check([s["label"] for s in plan["steps"]] == key["steps"], f"steps: {[s['label'] for s in plan['steps']]}")
by_step = {s["label"]: {f["path"]: f for f in s["fields"]} for s in plan["steps"]}
for step, fields in key["sources"].items():
    for path, want in fields.items():
        f = by_step.get(step, {}).get(path)
        if not f:
            fails.append(f"{step} -> {path}: missing")
            continue
        src = f["source"]
        got = [src["kind"]] + ([src["value"]] if src["kind"] == "constant" else [src.get("from")]) + ([src["text"]] if "text" in src else [])
        check(got == want, f"{step} -> {path}: expected {want}, got {got}")
        check(f["support"].startswith("4 of 4"), f"{step} -> {path}: seen in every order ({f['support']})")
qs = " ".join(q["about"] + " " + q["question"] for q in plan["questions"])
for about in key["questions_about"]:
    check(about in qs, f"a question about {about}")
check(len(plan["questions"]) == len(key["questions_about"]), f"only the questions that matter: {[q['about'] for q in plan['questions']]}")
check(any("checks first with step 1" in s for s in plan["standards"]), "the invoice is one per order by ref, checked first (step 1)")
strip = lambda p: json.dumps({k: v for k, v in p.items()}, sort_keys=True)  # noqa: E731
check(strip(plan) == strip(pseudo), "the same plan from pseudonymised recordings")
if fails:
    sys.exit("FAIL:\n  " + "\n  ".join(fails))
print("optum plan-service: every field's source matches the hand-written service; the right questions; same when pseudonymised")
