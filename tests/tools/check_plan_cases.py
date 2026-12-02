#!/usr/bin/env python3
"""plan-service, generate and replay for cases that aren't the model's workflow case
(tests/fixtures/plan-cases: hand-made recordings). py:leads_sync's cases are form responses
(a wrapped list, ids under "Id"), chosen by evidence over the model's "shop orders"; the CRM search
and contact are tied to them by the (trimmed, lower-cased) email; the contact is made only when the
search finds none (a branch, not two paths); the generated service polls, and replays every
response equivalent. py:vip_mail's cases are spreadsheet rows ({"id", "fields"}).

    check_plan_cases.py OPTUM_BINARY PYTHON"""
import contextlib
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile
import types

OPTUM, PY = sys.argv[1], sys.argv[2]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
FIX = os.path.join(ROOT, "tests", "fixtures", "plan-cases")
REC, MODEL, DEP, ANSWERS = (os.path.join(FIX, x) for x in ("recordings", "model.json", "deployment.json", "answers.json"))
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
run = lambda *a: subprocess.run([OPTUM, *a], capture_output=True, text=True)  # noqa: E731


def plan_for(target, *extra):
    r = run("plan-service", "--model", MODEL, "--recordings", REC, "--deployment", DEP, "--target", target, "-f", "json", *extra)
    if r.returncode != 0:
        sys.exit(f"FAIL: plan-service {target}: {r.stderr}")
    return json.loads(r.stdout)


def source(plan, label, path):
    for s in plan["steps"]:
        if s["label"] == label:
            for f in s["fields"]:
                if f["path"] == path:
                    return f["source"], f["support"]
    return None, None


# --- the plan
plan = plan_for("py:leads_sync")
CONTACT, CREATE, LEADS = "GET /api/v1/Contact", "POST /api/v1/Contact", "POST /api/docs/{}/tables/Leads/records"
check(plan["case"] == "forms records" and plan["case_choice"]["by"] == "evidence" and plan["case_choice"]["id_field"] == "Id",
      f"the case kind is forms records, by evidence, ids under Id: {plan['case']} {plan['case_choice']}")
check(plan["cases"] == 5 and plan["cases_on_main_path"] == 5, f"5 responses, all on the main path: {plan['cases']}, {plan['cases_on_main_path']}")
check([s["label"] for s in plan["steps"]] == [CONTACT, CREATE, LEADS], f"steps: {[s['label'] for s in plan['steps']]}")
create = plan["steps"][1]
check(create.get("only_if", {}).get("step") == 1 and create["only_if"]["found"] == "nothing" and plan["steps"][2].get("only_if") is None,
      f"the contact is made only if the search found nothing; the Leads row always: {create.get('only_if')}")
want = {
    (CONTACT, "query.where[0].value"): ("copy", "record.email", "5 of 5"),
    (CONTACT, "query.where[0].attribute"): ("constant", "emailAddress", "5 of 5"),
    (CREATE, "body.firstName"): ("copy", "record.first_name", "3 of 3"),
    (CREATE, "body.lastName"): ("copy", "record.last_name", "3 of 3"),
    (CREATE, "body.emailAddress"): ("copy", "record.email", "3 of 3"),
    (CREATE, "body.description"): ("template", "record.how_did_you_hear", "3 of 3"),
    (CREATE, "headers.x-skip-duplicate-check"): ("constant", "true", "3 of 3"),
    (LEADS, "body.records[0].fields.email"): ("copy", "record.email", "5 of 5"),
    (LEADS, "body.records[0].fields.source"): ("copy", "record.how_did_you_hear", "5 of 5"),
    (LEADS, "body.records[0].fields.response_id"): ("copy", "record.Id", "5 of 5"),
    (LEADS, "path.p1"): ("constant", "dL3ad5sD0c8x2Q", "5 of 5"),
}
for (label, path), (kind, frm, support) in want.items():
    src, sup = source(plan, label, path)
    got = src and (src["kind"], src.get("value", src.get("from")))
    check(got == (kind, frm) and sup.startswith(support), f"{label} -> {path}: expected {kind} {frm} ({support}), got {src} ({sup})")
src, _ = source(plan, CREATE, "body.description")
check(src and src.get("text") == "Signed up through the website form (heard via {record.how_did_you_hear})", f"the description's pattern: {src}")
for label, path in ((CONTACT, "query.where[0].value"), (CREATE, "body.emailAddress"), (LEADS, "body.records[0].fields.email")):
    src, _ = source(plan, label, path)
    check(src and src.get("normalised") == "trimmed and lower-cased", f"{label} -> {path}: a copy trimmed and lower-cased ({src})")
src, _ = source(plan, CREATE, "body.firstName")
check(src and "normalised" not in src, "a copy that needed no normalising says none")
about = sorted(q["about"] for q in plan["questions"])
check(about == ["path: " + CONTACT + " → " + LEADS, "trigger", "untied: " + CONTACT],
      f"the branch, the trigger, and the call tied to no case are questions: {about}")
branch_q = [q["question"] for q in plan["questions"] if q["about"].startswith("path: ")]
check(branch_q and "found something" in branch_q[0] and "In all 2" in branch_q[0], f"the branch's question gives its evidence: {branch_q}")
check(plan["trigger"]["observed_poll"]["reads"] == 2 and plan["trigger"]["observed_poll"]["operation"] == "GET /api/v2/tables/{}/records",
      f"how the old component found its work: {plan['trigger'].get('observed_poll')}")
check(any("checks first with step 1" in s and "body.emailAddress" in s for s in plan["standards"]),
      f"the contact is one per email, checked first by step 1: {plan['standards']}")
# The other component's search (an email no response has) is tied to nothing: a question, never dropped.
check(plan["trigger"].get("calls_tied_to_no_case") == {CONTACT: 1} and
      plan["trigger"].get("old_found_work_by") == {"GET /api/v2/tables/{}/records": 2},
      f"the unrelated search stays untied, apart from the polls: {plan['trigger']}")
# Named instead of chosen: the same plan; naming a kind the target doesn't read leaves no cases.
named = plan_for("py:leads_sync", "--case", "forms records")
check(named["case_choice"]["by"] == "named" and named["steps"] == plan["steps"], "--case forms records gives the same steps")
check(plan_for("py:leads_sync", "--case", "shop orders")["cases"] == 0, "--case shop orders: no case of that kind here")

# Spreadsheet rows ({"id", "fields"}) as the case.
vip = plan_for("py:vip_mail")
check(vip["case"] == "sheets VIPs" and vip["cases"] == 3 and vip["case_choice"]["id_field"] == "id", f"sheets VIPs, 3 rows: {vip['case']} {vip['cases']}")
src, sup = source(vip, "POST /api/campaigns/vip/send", "body.to")
check(src and src["kind"] == "copy" and src["from"] == "VIP.email" and sup.startswith("3 of 3"), f"the mail goes to the row's email field: {src}")
src, _ = source(vip, "POST /api/campaigns/vip/send", "body.greeting")
check(src and src.get("text") == "Dear {VIP.name}", f"the greeting's pattern: {src}")

# --- generate and replay
with tempfile.TemporaryDirectory() as d:
    pf, bench, mirror, svc = (os.path.join(d, x) for x in ("plan.json", "bench.jsonl", "mirror.json", "svc"))
    json.dump(plan, open(pf, "w"))
    h = run("generate", "--plan", pf, "--hash").stdout.strip()
    run("audit", "init-test-bench", bench)
    run("audit", "approve-test", bench, "--stage", "plan:py:leads_sync", "--step", h, "--reason", "plan-cases test")
    gen = lambda out: run("generate", "--plan", pf, "--answers", ANSWERS, "--audit", bench, "--store",  # noqa: E731
                          os.path.join(ROOT, "Core", "store"), "-o", out, "--test-bench")
    g = gen(svc)
    check(g.returncode == 0, f"generated: {g.stderr}")
    check(gen(os.path.join(d, "again")).returncode == 0 and open(os.path.join(svc, "service.py")).read() ==
          open(os.path.join(d, "again", "service.py")).read(), "the same service both times")
    code = open(os.path.join(svc, "service.py")).read()
    check("if not found(r1):" in code and "norm_text(record[\"email\"])" in code and "params=bracket_query(q1)" in code and
          "headers=h2" in code and "def poll_once():" in code and os.path.exists(os.path.join(svc, "migrations", "0002_generated_cursor.up.sql")),
          "the service has the branch, the normalised email, the query, the header and the poll")
    p = run("replay", "prepare", "--model", MODEL, "--recordings", REC, "--deployment", DEP, "--target", "py:leads_sync", "-o", mirror)
    check(p.returncode == 0, f"mirror prepared: {p.stderr}")
    r = run("replay", "run", "--service", svc, "--mirror", mirror, "--python", PY, "-f", "json")
    rep = json.loads(r.stdout or "{}")
    check(r.returncode == 0 and rep.get("summary", {}).get("equivalent") == 5 and rep["summary"]["coverage"] == 100.0,
          f"5 of 5 responses equivalent at full coverage: {rep.get('summary')} {r.stderr[-400:]}")
    check(sorted(c["writes"] for c in rep.get("cases", [])) == [1, 1, 2, 2, 2], "two writes where the contact was new, one where it was known")
    # Without the branch, the known people get a second contact: caught, on exactly those two.
    mut = os.path.join(d, "mutant")
    shutil.copytree(svc, mut)
    sp = os.path.join(mut, "service.py")
    text = open(sp).read()
    open(sp, "w").write(text.replace("if not found(r1):", "if True:"))
    rep = json.loads(run("replay", "run", "--service", mut, "--mirror", mirror, "--python", PY, "-f", "json").stdout)
    bad = sorted(c["case"] for c in rep["cases"] if c["verdict"] == "differs")
    check(bad == ["10", "8"], f"without the branch, responses 8 and 10 (known to the CRM) differ: {bad}")

    # The poll, with stand-ins for the platform and the tools: each new response once, the cursor after it.
    store = {"cursor": None, "claims": {}}

    class Tx:
        def execute(self, sql, params=None):
            if sql.startswith("insert into generated_cursor"):
                store["cursor"] = params[0]
            row = (store["cursor"],) if store["cursor"] is not None else None
            return types.SimpleNamespace(fetchone=lambda: row)

        def audit(self, *a, **k):
            pass

    class Claim:
        def __init__(self, key):
            self.key, self.done, self.busy = key, store["claims"].get(key) == "done", False

        def finish(self, result, also=None):
            if also:
                also(Tx())
            store["claims"][self.key] = "done"

        def release(self, reason):
            store["claims"].pop(self.key, None)

    platform = types.ModuleType("optum_platform")
    platform.ClaimLost = type("ClaimLost", (Exception,), {})
    platform.Platform = type("Platform", (), {"__init__": lambda self, *a, **k: None, "migrate": lambda self: 1,
                                              "transaction": lambda self, actor: contextlib.nullcontext(Tx()),
                                              "claim": lambda self, key, actor: Claim(key)})
    sys.modules["optum_platform"] = platform
    try:
        import requests  # noqa: F401
    except ImportError:
        sys.modules["requests"] = types.ModuleType("requests")
    os.environ.update({"SERVICE_DSN": "x", "MODE": "live"})
    spec = importlib.util.spec_from_file_location("generated_leads", os.path.join(svc, "service.py"))
    gen_svc = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gen_svc)
rows = {7: {"Id": 7, "email": "x7@example.com", "first_name": "A", "last_name": "B", "how_did_you_hear": "ad"},
        8: {"Id": 8, "email": "x8@example.com", "first_name": "C", "last_name": "D", "how_did_you_hear": "friend"}}
calls = []


def fake_forms(method, path, body=None, params=None, headers=None):
    calls.append(("forms", method, path, params))
    if path.endswith("/records"):
        last = int(params["where"].split(",")[2].rstrip(")"))
        return {"list": [r for i, r in rows.items() if i > last], "pageInfo": {}}
    return rows[int(path.rsplit("/", 1)[1])]


def fake_crm(method, path, body=None, params=None, headers=None):
    calls.append(("crm", method, path, params or body))
    return {"total": 0, "list": []} if method == "GET" else {"id": "n1"}


gen_svc.call_forms, gen_svc.call_crm = fake_forms, fake_crm
gen_svc.call_sheets = lambda method, path, body=None, params=None, headers=None: calls.append(("sheets", method, path, body)) or {"records": [{"id": 1}]}
check(gen_svc.poll_once() == 2 and store["cursor"] == "8", f"the first poll handles 7 and 8 and moves the cursor to 8: {store['cursor']}")
check(calls[0][3] == {"where": "(Id,gt,0)", "sort": "Id", "limit": 200}, f"it asks for responses after the start: {calls[0]}")
check(("crm", "GET", "/api/v1/Contact", {"maxSize": "1", "select": "id", "where[0][attribute]": "emailAddress", "where[0][type]": "equals",
                                          "where[0][value]": "x7@example.com"}) in calls, "the CRM search in the recorded form")
n = len(calls)
check(gen_svc.poll_once() == 0 and calls[n][3]["where"] == "(Id,gt,8)" and len(calls) == n + 1, "the next poll asks after 8 and finds nothing new")
if fails:
    sys.exit("FAIL:\n  " + "\n  ".join(fails))
print("optum plan/generate/replay for other case kinds: form responses chosen by evidence, the search-then-create branch, "
      "a normalised email; generated, polled and replayed equivalent; spreadsheet rows as cases")
