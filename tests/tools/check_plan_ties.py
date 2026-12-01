#!/usr/bin/env python3
"""plan-service ties every step of the work to its case (audit W3, W4), on tests/fixtures/plan-ties:
shop orders become invoices with a tax lookup, one line per order line, and a discount only for VIP
customers (decided by the CRM's answer).

- the tax lookup, made once and reused for every order, is a step of each, tied by its answer's id
  being sent as tax_id; tax_id comes from it, not "constant 7" (W4);
- another component on the same client making the same call is named, and asked about;
- the lines are tied by the invoice id in their path, and are a loop over order.lines;
- the discount is made only when the CRM answers tier = "vip": a branch on another system's value;
- nothing is left untied; the generated service replays all five orders equivalent, and a service
  without the loop, or without the condition, is caught on exactly the orders it changes.

    check_plan_ties.py OPTUM_BINARY PYTHON"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

OPTUM, PY = sys.argv[1], sys.argv[2]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
FIX = os.path.join(ROOT, "tests", "fixtures", "plan-ties")
REC, MODEL, DEP, ANSWERS = (os.path.join(FIX, x) for x in ("recordings", "model.json", "deployment.json", "answers.json"))
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
run = lambda *a: subprocess.run([OPTUM, *a], capture_output=True, text=True)  # noqa: E731

r = run("plan-service", "--model", MODEL, "--recordings", REC, "--deployment", DEP, "--target", "py:invoice_sync", "-f", "json")
if r.returncode != 0:
    sys.exit(f"FAIL: plan-service: {r.stderr}")
plan = json.loads(r.stdout)
steps = {s["label"]: s for s in plan["steps"]}
TAX, INV, LINES, CONTACTS, DISC = ("GET /api/taxes", "POST /api/invoices", "POST /api/invoices/{}/lines", "GET /api/contacts",
                                   "POST /api/invoices/{}/discounts")
check([s["label"] for s in plan["steps"]] == ["GET /api/orders/{}", TAX, INV, LINES, CONTACTS, DISC], f"steps: {list(steps)}")
check(plan["cases"] == 5 and plan["cases_on_main_path"] == 5, f"all 5 orders on the main path: {plan['cases']} {plan['cases_on_main_path']}")


def src(label, path):
    for f in steps.get(label, {}).get("fields", []):
        if f["path"] == path:
            return f["source"].get("kind"), f["source"].get("from", f["source"].get("value"))
    return None


check(src(INV, "body.tax_id") == ("lookup", "step2.result.items[0].id"), f"W4: tax_id from the tax lookup: {src(INV, 'body.tax_id')}")
check(plan["calls_tied_to_cases_by"].get("a lookup about no order in particular, its result used for each") == 5,
      f"the tax, looked up once and reused, is each order's step: {plan['calls_tied_to_cases_by']}")
check(plan.get("shares_its_client_with") == {"py:contact_report": ["crm GET /api/contacts"]} and "shared client" in [q["about"] for q in plan["questions"]],
      f"another component on the same client, making the same call, is named and asked about: {plan.get('shares_its_client_with')}")
check(steps.get(LINES, {}).get("for_each", {}).get("over") == "order.lines", f"the lines are a loop over order.lines: {steps.get(LINES)}")
for path, frm in (("body.sku", "order.lines[*].sku"), ("body.qty", "order.lines[*].qty"), ("body.unit_price", "order.lines[*].price"),
                  ("path.p1", "step3.result.id"), ("body.tax_id", "step2.result.items[0].id")):
    check(src(LINES, path) and src(LINES, path)[1] == frm, f"lines {path} from {frm}: {src(LINES, path)}")
oi = steps.get(DISC, {}).get("only_if", {})
check(oi.get("step") == 5 and oi.get("field") == "items[0].tier" and oi.get("equals") == "vip", f"the discount only for VIPs: {oi}")
check(src(DISC, "body.percent") == ("constant", 10), f"the discount's percent: {src(DISC, 'body.percent')}")
check("calls_tied_to_no_case" not in plan["trigger"], f"nothing untied: {plan['trigger'].get('calls_tied_to_no_case')}")
about = [q["about"] for q in plan["questions"]]
check(not any(a.startswith(("untied:", "repeats:")) for a in about) and not any("constant" in q["question"] and "setting" in q["question"]
                                                                                for q in plan["questions"]), f"no untied or setting questions: {about}")

# Calls told apart by the script that made them (the kernel observer's "process.program"): another
# script on the same client looks the same customers up; recorded with its script, it stays out.
with tempfile.TemporaryDirectory() as d:
    rec2 = os.path.join(d, "recordings")
    os.makedirs(rec2)
    extra = []
    for tool in ("shop", "accounting", "crm"):
        lines = [json.loads(x) for x in open(os.path.join(REC, f"{tool}.jsonl"))]
        if tool == "crm":
            for x in list(lines):  # contact_report: the same lookup, a second later, for its own report
                y = json.loads(json.dumps(x))
                y["started"] = y["started"][:17] + "%06.3fZ" % (float(y["started"][17:23]) + 0.5)
                extra.append(y)
        for x in lines:
            x["process"] = {"name": "python3", "program": "/app/invoice_sync.py"}
        with open(os.path.join(rec2, f"{tool}.jsonl"), "w") as f:
            for x in lines + (extra if tool == "crm" else []):
                if x in extra:
                    x["process"] = {"name": "python3", "program": "/app/contact_report.py"}
                f.write(json.dumps(x) + "\n")

    def plan_on(recordings):
        rr = run("plan-service", "--model", MODEL, "--recordings", recordings, "--deployment", DEP, "--target", "py:invoice_sync", "-f", "json")
        return json.loads(rr.stdout) if rr.returncode == 0 else {"error": rr.stderr}

    named = plan_on(rec2)
    check(named.get("calls_attributed_by", "").startswith("the script") and "shared client" not in [q["about"] for q in named.get("questions", [])],
          f"by script: no shared-client question: {named.get('calls_attributed_by')} {[q['about'] for q in named.get('questions', [])]}")
    check(named.get("steps") == plan["steps"] and named.get("cases_on_main_path") == 5, "by script: the same steps, the other script's calls left out")
    for x in extra:
        del x["process"]
    with open(os.path.join(rec2, "crm.jsonl"), "a") as f:
        f.writelines(json.dumps(x) + "\n" for x in extra)  # the same calls again, unnamed: the client alone can't tell
    mixed = plan_on(rec2)
    check(mixed.get("steps") != plan["steps"] or "shared client" in [q["about"] for q in mixed.get("questions", [])],
          "unnamed, the other script's calls change the plan or are asked about")

with tempfile.TemporaryDirectory() as d:
    pf, bench, mirror, svc = (os.path.join(d, x) for x in ("plan.json", "bench.jsonl", "mirror.json", "svc"))
    json.dump(plan, open(pf, "w"))
    h = run("generate", "--plan", pf, "--hash").stdout.strip()
    run("audit", "init-test-bench", bench)
    run("audit", "approve-test", bench, "--stage", "plan:py:invoice_sync", "--step", h, "--reason", "plan-ties test")
    g = run("generate", "--plan", pf, "--answers", ANSWERS, "--audit", bench, "--store", os.path.join(ROOT, "Core", "store"), "-o", svc, "--test-bench")
    check(g.returncode == 0, f"generated: {g.stderr}")
    code = open(os.path.join(svc, "service.py")).read() if g.returncode == 0 else ""
    check('for it in order["lines"]:' in code and 'if value_at(lambda: r5["items"][0]["tier"]) == "vip":' in code and
          code.count("if not found(r2):") == 1, "the service has the loop, the VIP condition, and one stop for a missing tax")
    p = run("replay", "prepare", "--model", MODEL, "--recordings", REC, "--deployment", DEP, "--plan", pf, "-o", mirror)
    check(p.returncode == 0, f"mirror: {p.stderr}")

    def replay(service):
        rr = run("replay", "run", "--service", service, "--mirror", mirror, "--python", PY, "-f", "json")
        return json.loads(rr.stdout or "{}"), rr.stderr

    rep, err = replay(svc)
    check(rep.get("summary", {}).get("equivalent") == 5 and rep["summary"]["coverage"] == 100.0, f"5 of 5 equivalent: {rep.get('summary')} {err[-300:]}")
    check(sorted((c["case"], c["writes"]) for c in rep.get("cases", [])) == [("101", 4), ("102", 2), ("103", 5), ("104", 2), ("105", 4)],
          f"writes per order: invoice, its lines, a VIP's discount: {[(c['case'], c['writes']) for c in rep.get('cases', [])]}")

    def mutant(name, old, new):
        m = os.path.join(d, name)
        shutil.copytree(svc, m)
        sp = os.path.join(m, "service.py")
        text = open(sp).read()
        check(old in text, f"mutant {name}: {old!r} in the service")
        open(sp, "w").write(text.replace(old, new))
        rep, _ = replay(m)
        return sorted(c["case"] for c in rep.get("cases", []) if c["verdict"] == "differs")

    check(mutant("one-line", 'for it in order["lines"]:', 'for it in order["lines"][:1]:') == ["101", "103", "105"],
          "only the first line: caught on the orders with several")
    check(mutant("every-discount", '== "vip":', '!= None:') == ["102", "104"], "a discount for everyone: caught on the non-VIPs")

if fails:
    print("FAIL:\n  " + "\n  ".join(fails))
    sys.exit(1)
print("plan-ties: the lookup, the per-line loop and the VIP condition are steps; replayed 5 of 5; mutants caught")
