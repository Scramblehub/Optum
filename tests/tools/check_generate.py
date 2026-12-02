#!/usr/bin/env python3
"""optum generate on the plan fixture: it refuses without two approvals of the exact plan and with
an unanswered question; it gives byte-identical files when run twice; and the generated service,
run with stand-in clients that record its calls, makes the calls the old n8n flow made for an
order (the recorded ones), plus only what the answers add (reading the order by id, the tax found
by name).

    check_generate.py OPTUM_BINARY PYTHON"""
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import types

OPTUM, PY = sys.argv[1], sys.argv[2]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
FIX = os.path.join(ROOT, "tests", "fixtures", "plan")
DEP = os.path.join(ROOT, "testco", "deployment.json")
ANSWERS = os.path.join(ROOT, "testco", "stages", "stage1-answers.json")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
run = lambda *a: subprocess.run([OPTUM, *a], capture_output=True, text=True)  # noqa: E731

with tempfile.TemporaryDirectory() as d:
    model, plan, audit = (os.path.join(d, x) for x in ("model.json", "plan.json", "audit.jsonl"))
    subprocess.run([OPTUM, "model", os.path.join(ROOT, "testco", "company"), "--adapter",
                    f"{PY} {os.path.join(ROOT, 'Core', 'adapters', 'n8n', 'optum_n8n.py')}", "--recordings",
                    os.path.join(FIX, "recordings"), "--n8n", os.path.join(ROOT, "testco", "company", "n8n"),
                    "--deployment", DEP, "-f", "json", "-o", model], check=True, capture_output=True)
    subprocess.run([OPTUM, "plan-service", "--model", model, "--recordings", os.path.join(FIX, "recordings"), "--deployment",
                    DEP, "--target", "n8n:orders-to-accounting", "-f", "json", "-o", plan], check=True, capture_output=True)
    gen = lambda out, answers=ANSWERS: run("generate", "--plan", plan, "--answers", answers, "--audit", audit,  # noqa: E731
                                           "--store", os.path.join(ROOT, "Core", "store"), "-o", out)
    r = gen(os.path.join(d, "a"))
    check(r.returncode != 0 and "needs two people's approval" in r.stderr, "refused without approval")
    h = run("generate", "--plan", plan, "--hash").stdout.strip()
    run("audit", "approve", audit, "--stage", "plan:n8n:orders-to-accounting", "--step", h, "--by", "Ana")
    check(gen(os.path.join(d, "a")).returncode != 0, "refused with one approver")
    run("audit", "approve", audit, "--stage", "plan:n8n:orders-to-accounting", "--step", h, "--by", "Ana", "--by", "Ben")
    partial = json.load(open(ANSWERS))
    partial["answers"].pop("trigger")
    pa = os.path.join(d, "partial.json")
    json.dump(partial, open(pa, "w"))
    r = gen(os.path.join(d, "a"), pa)
    check(r.returncode != 0 and "trigger" in r.stderr, "refused with an unanswered question")
    check(gen(os.path.join(d, "a")).returncode == 0 and gen(os.path.join(d, "b")).returncode == 0, "generates once approved and answered")
    # The test bench: its automated approval works only on a test-bench log, only with --test-bench,
    # and says so in the generated code.
    bench = os.path.join(d, "bench.jsonl")
    run("audit", "init-test-bench", bench)
    check(run("audit", "approve-test", audit, "--stage", "plan:n8n:orders-to-accounting", "--step", h, "--reason", "x").returncode != 0,
          "the test approver refuses a real log")
    run("audit", "approve-test", bench, "--stage", "plan:n8n:orders-to-accounting", "--step", h, "--reason", "test company run")
    tb = lambda out, *extra: run("generate", "--plan", plan, "--answers", ANSWERS, "--audit", bench,  # noqa: E731
                                 "--store", os.path.join(ROOT, "Core", "store"), "-o", out, *extra)
    check(tb(os.path.join(d, "t1")).returncode != 0, "a test-bench approval is refused unless --test-bench is given")
    r = tb(os.path.join(d, "t2"), "--test-bench")
    check(r.returncode == 0 and json.loads(r.stdout)["approved_on_test_bench"], "accepted on the test bench with --test-bench")
    check("TEST BENCH" in open(os.path.join(d, "t2", "service.py")).read(), "the generated code says it was approved on the test bench")
    check("TEST BENCH" not in open(os.path.join(d, "a", "service.py")).read(), "people-approved code doesn't")
    for f in ("service.py", "migrations/0001_generated_drafts.up.sql"):
        check(open(os.path.join(d, "a", f)).read() == open(os.path.join(d, "b", f)).read(), f"{f}: the same both times")

    # The generated service, with stand-ins for the platform and its clients.
    platform = types.ModuleType("optum_platform")
    platform.ClaimLost = type("ClaimLost", (Exception,), {})
    platform.Platform = type("Platform", (), {"__init__": lambda self, *a, **k: None, "migrate": lambda self: 1})
    sys.modules["optum_platform"] = platform
    # The store's clients import requests; the test replaces the clients, so a stand-in is enough
    # where it isn't installed (CI's Python, for one).
    try:
        import requests  # noqa: F401
    except ImportError:
        sys.modules["requests"] = types.ModuleType("requests")
    os.environ.update({"SERVICE_DSN": "x", "MODE": "live"})
    spec = importlib.util.spec_from_file_location("generated", os.path.join(d, "a", "service.py"))
    svc = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(svc)

shop = {}
for line in open(os.path.join(FIX, "recordings", "shop.jsonl")):
    rec = json.loads(line)
    if rec["client"] == "hooks":
        shop[rec["response"]["body"]["id"]] = rec["response"]["body"]  # the order as the webhook left it: processing
calls = []


def fake_shop(method, path, body=None):
    calls.append(("shop", method, path, body))
    return shop[int(path.rsplit("/", 1)[1])] if method == "GET" else {}


def fake_accounting(model, method, args, kwargs=None):
    calls.append(("accounting", model, method, json.loads(json.dumps(args)), kwargs or {}))
    return {"search_count": 0, "create": 102}.get(method, [9] if model == "res.partner" else [3] if model == "account.tax" else True)


svc.call_shop, svc.call_accounting = fake_shop, fake_accounting
svc.run(42, {})
# The old flow's calls for order 42, as recorded.
recorded = []
for line in open(os.path.join(FIX, "recordings", "accounting.jsonl")):
    rec = json.loads(line)
    a = rec["request"]["body"]["params"]["args"]
    if json.dumps(a).find("42") >= 0 or (a[4] == "action_post" and a[5] == [[102]]) or (a[3] == "res.partner" and "ben@" in json.dumps(a)):
        recorded.append(("accounting", a[3], a[4], a[5], a[6] if len(a) > 6 else {}))
made = [c for c in calls if c[0] == "accounting" and c[1] != "account.tax"]
check(made == recorded, "the generated service's accounting calls equal the recorded ones for order 42:\n    made     " +
      "\n             ".join(map(str, made)) + "\n    recorded " + "\n             ".join(map(str, recorded)))
check(calls[0] == ("shop", "GET", "/wp-json/wc/v3/orders/42", None), "it reads the order by id first (an answer)")
check(("accounting", "account.tax", "search", [[["name", "=", "VAT 20% (incl.)"], ["type_tax_use", "=", "sale"]]], {"limit": 1}) in calls,
      "the tax is found by name (an answer), not the recorded id")
check(calls[-1] == ("shop", "PUT", "/wp-json/wc/v3/orders/42", {"status": "completed"}), "it completes the order last")
if fails:
    sys.exit("FAIL:\n  " + "\n  ".join(fails))
print("optum generate: refuses without approval or answers; deterministic; the generated service makes the old flow's calls")
