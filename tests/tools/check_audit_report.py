#!/usr/bin/env python3
"""optum audit-report: Optum Audit as one document (docs/plans/end-goal-gaps.md, gap 4). From a real
optum discover run (Slack with unused seats, Asana nobody uses, with seats too; a second CRM beside
HubSpot, which has spare seats; a third CRM nobody uses) and a model (a paid system nothing called,
glue that could go, billing done twice): the stages, cheapest to act on first, each with its saving
and basis; each tool counted once, under its strongest action (Asana cancelled, not also
right-sized; Zoho cancelled, not also dropped in the consolidation; HubSpot, kept by it, not
right-sized), and the total from those; the renewals
calendar; the tools nobody declared; a paid system with no known cost reported without a guessed
figure; each tool's decision (keep, build, cancel, consolidate) and the saving if the person builds
their own software; and the brief for their AI (-f ai: the ground rules, what to build, what the audit
can't have seen, the decision set as JSON), with two activity logs attached beside it as CSV, not printed:
apps.csv (each application's sessions from recordings, split at a 30-minute gap, and its sign-ins,
people as "person N") and calls.csv (every call, ids templated out, the program by file name only); a
system whose terms aren't recorded is left out of both.

    check_audit_report.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
CATALOG = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "Core", "catalog", "vendors.json")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731

with tempfile.TemporaryDirectory() as d:
    with open(os.path.join(d, "signins.jsonl"), "w") as f:
        for i in range(6):
            f.write(json.dumps({"time": "2026-11-20T09:00:00Z" if i < 4 else "2026-08-01T09:00:00Z", "user": f"u{i}@co.example", "app": "Slack"}) + "\n")
        f.write(json.dumps({"time": "2026-11-25T09:00:00Z", "user": "u0@co.example", "app": "HubSpot"}) + "\n")
        for i in range(2):
            f.write(json.dumps({"time": "2026-08-10T09:00:00Z", "user": f"u{i}@co.example", "app": "Asana"}) + "\n")
        f.write(json.dumps({"time": "2026-08-12T09:00:00Z", "user": "u3@co.example", "app": "Zoho"}) + "\n")
    with open(os.path.join(d, "card.csv"), "w") as f:
        f.write("date,merchant,amount,currency\n")
        for m in ("09", "10", "11"):
            f.write(f"2026-{m}-05,Slack,400,GBP\n2026-{m}-07,Asana,150,GBP\n2026-{m}-08,Zoho,80,GBP\n2026-{m}-09,Pipedrive,60,GBP\n")
        f.write("2025-12-20,HubSpot,3600,GBP\n2024-12-20,HubSpot,3600,GBP\n")
    json.dump({"Slack": {"paid": 10, "basis": "admin API"}, "Asana": {"paid": 5, "basis": "admin API"}, "HubSpot": {"paid": 3, "basis": "admin API"}},
              open(os.path.join(d, "seats.json"), "w"))
    json.dump({"systems": {"crm": {"vendor": "HubSpot", "subscription": True}, "forms": {"subscription": True}}}, open(os.path.join(d, "dep.json"), "w"))
    disc = os.path.join(d, "discovery.json")
    r = subprocess.run([OPTUM, "discover", "--catalog", CATALOG, "--sign-ins", os.path.join(d, "signins.jsonl"), "--expenses", os.path.join(d, "card.csv"),
                        "--seats", os.path.join(d, "seats.json"), "--deployment", os.path.join(d, "dep.json"), "--as-of", "2026-11-30", "-f", "json", "-o", disc],
                       capture_output=True, text=True)
    check(r.returncode == 0, f"discover: {r.stderr[-300:]}")
    model = {"components": [{"id": "py:nightly_sync", "replaceability": {"class": "independently_removable", "reason": "covered by the flow", "confidence": "inferred"}},
                            {"id": "js:webhook", "replaceability": {"class": "essential", "reason": "only it marks orders paid", "confidence": "recorded"}}],
             "simplicity": {"services_paid_for": {"value": 2, "paid": [{"system": "crm", "used": True}, {"system": "forms", "used": False}]}},
             "capabilities": [{"name": "billing", "case": "shop orders", "implementations": [{"component": "py:nightly_sync"}, {"component": "n8n:flow"}]},
                              {"name": "reporting", "case": "shop orders", "implementations": [{"component": "py:report"}]}]}
    mf = os.path.join(d, "model.json")
    json.dump(model, open(mf, "w"))
    base = [OPTUM, "audit-report", "--discovery", disc, "--model", mf, "--company", "Test Co"]
    r = subprocess.run(base + ["-f", "json"], capture_output=True, text=True)
    check(r.returncode == 0, f"audit-report: {r.stderr[-300:]}")
    rep = json.loads(r.stdout) if r.returncode == 0 else {}
    st = {s["stage"]: s for s in rep.get("stages", [])}
    names = [s["stage"] for s in rep.get("stages", [])]
    check(names == ["right-size seats", "cancel what isn't used", "consolidate tools doing the same job", "retire the glue that could go"],
          f"the stages, cheapest to act on first: {names}")
    rs = st.get("right-size seats", {})
    check(rs.get("monthly_saving") == 240.0 and [i["tool"] for i in rs.get("items", [])] == ["Slack"],
          f"Slack's 6 unused seats only (Asana is cancelled, HubSpot kept by the consolidation): {rs}")
    cancel = {i["tool"]: i for i in st.get("cancel what isn't used", {}).get("items", [])}
    check(cancel.get("Asana", {}).get("monthly") == 150.0, f"Asana: paid, nobody signed in: {cancel}")
    check(cancel.get("Zoho", {}).get("monthly") == 80.0, f"Zoho: paid, nobody signed in: {cancel}")
    check("forms" in cancel and cancel["forms"]["monthly"] is None and "no cost found" in cancel["forms"]["basis"],
          f"forms: paid, nothing called it; no cost found, none guessed: {cancel.get('forms')}")
    cons = st.get("consolidate tools doing the same job", {}).get("items", [{}])[0]
    check(cons.get("keep") == "HubSpot" and cons.get("drop") == ["Pipedrive"] and cons.get("monthly") == 60.0,
          f"two CRMs left once Zoho is cancelled: keep the one in use: {cons}")
    seen = {}
    for s_ in rep.get("stages", []):
        for i in s_.get("items", []):
            for tool in ([i["tool"]] if "tool" in i else i.get("drop", [])):
                seen.setdefault(tool, []).append(s_["stage"])
    check(all(len(v) == 1 for v in seen.values()), f"each tool in one stage: {seen}")
    glue = st.get("retire the glue that could go", {})
    check(glue.get("monthly_saving") is None and [i["component"] for i in glue.get("items", [])] == ["py:nightly_sync"],
          f"the glue that could go: no bill claimed for it: {glue}")
    check(rep.get("summary", {}).get("potential_monthly_saving") == 530.0 and rep["summary"]["potential_yearly_saving"] == 6360.0,
          f"240 + (150 + 80) + 60, each tool once: {rep.get('summary')}")
    check([x["tool"] for x in rep.get("renewals", [])] == ["Slack", "Asana", "Zoho", "Pipedrive", "HubSpot"], f"renewals in the next 90 days, in order: {rep.get('renewals')}")
    check(set(rep.get("undeclared", [])) == {"Slack", "Asana", "Zoho", "Pipedrive"}, f"nobody declared: {rep.get('undeclared')}")
    check([o["capability"] for o in rep.get("overlap", [])] == ["billing"], f"billing done twice: {rep.get('overlap')}")
    dec = {x["tool"]: x for x in rep.get("decisions", [])}
    check(dec.get("Slack", {}).get("decision") == "keep" and dec["Slack"].get("also") == "right-size seats", f"Slack: chat is kept, its seats right-sized: {dec.get('Slack')}")
    check(dec.get("HubSpot", {}).get("decision") == "build" and "records" in dec["HubSpot"].get("detail", {}), f"HubSpot: a CRM your own software can replace: {dec.get('HubSpot')}")
    check(dec.get("Pipedrive", {}).get("decision") == "consolidate" and dec["Pipedrive"].get("into") == "HubSpot", f"Pipedrive into HubSpot: {dec.get('Pipedrive')}")
    check(dec.get("Asana", {}).get("decision") == "cancel" and dec.get("Zoho", {}).get("decision") == "cancel", "unused: cancelled, not built")
    yb = rep.get("if_you_build", {})
    check(yb.get("tools") == ["HubSpot"] and yb.get("monthly_saving") == 300.0 and yb.get("total_with_stages_monthly") == 830.0,
          f"if you build: HubSpot's 300 a month, on top of the 530: {yb}")
    ai = subprocess.run(base + ["-f", "ai"], capture_output=True, text=True)
    check(ai.returncode == 0 and ai.stdout.startswith("# Build your own software, save money"), f"the AI brief: {ai.stderr[-200:]}")
    for must in ("## 2. Ground rules", "Never replace a tool marked *keep*", "Never cancel a subscription", "### 5.1 The application's shape",
                 "Replacing HubSpot (crm)", "**Records to model:**", "**Accepted when:**", "## 9. Before planning ends",
                 "**not the limit**", "Seasonal and cyclical work", "**let the person judge**", "Tools they use that Optum never saw"):
        check(must in ai.stdout, f"the brief says: {must}")
    block = ai.stdout.split("```json\n", 1)[-1].split("\n```", 1)[0]
    try:
        data = json.loads(block)
        check([x["tool"] for x in data["decisions"]] == [x["tool"] for x in rep["decisions"]], "the decision set, as JSON, matches the report")
    except ValueError as e:
        check(False, f"the brief's JSON parses: {e}")
    # The activity logs, attached beside the brief.
    rec_dir = os.path.join(d, "rec")
    os.makedirs(rec_dir)

    def call(tool, t, method, path, ms, proc=None):
        r = {"recording_version": "0.1", "tool": tool, "started": t, "duration_ms": ms, "method": method, "path": path, "query": {},
             "request": {"headers": {}, "body": None}, "response": {"status": 200, "headers": {}, "body": {"id": 1}}, "client": "glue"}
        if proc:
            r["process"] = {"binary": proc, "pid": 7}
        return json.dumps(r) + "\n"
    open(os.path.join(rec_dir, "crm.jsonl"), "w").write(
        call("crm", "2026-11-24T09:00:00.000Z", "GET", "/contacts/1001?email=x@co.example", 40, "/home/someone/bin/sync.py")
        + call("crm", "2026-11-24T09:10:00.000Z", "POST", "/deals", 120) + call("crm", "2026-11-24T14:00:00.000Z", "GET", "/contacts/1002", 40))
    open(os.path.join(rec_dir, "secret.jsonl"), "w").write(call("secret", "2026-11-24T09:01:00.000Z", "GET", "/x", 5))
    depl = os.path.join(d, "dep-logs.json")
    json.dump({"systems": {"crm": {"vendor": "HubSpot", "terms": {"observe": "allowed"}}, "secret": {}}}, open(depl, "w"))
    brief = os.path.join(d, "out", "brief.md")
    os.makedirs(os.path.dirname(brief))
    r = subprocess.run(base + ["-f", "ai", "-o", brief, "--recordings", rec_dir, "--deployment", depl, "--sign-ins", os.path.join(d, "signins.jsonl")],
                       capture_output=True, text=True)
    check(r.returncode == 0 and "secret" in r.stderr, f"the brief with its logs; the system with no terms left out: {r.stderr[-300:]}")
    apps = open(os.path.join(d, "out", "brief.apps.csv")).read().splitlines() if r.returncode == 0 else []
    calls = open(os.path.join(d, "out", "brief.calls.csv")).read().splitlines() if r.returncode == 0 else []
    check(apps[:1] == ["app,source,who,start,end,duration_s,events"] and calls[:1] == ["at,app,client,method,operation,status,duration_ms,process"],
          f"the CSV headers: {apps[:1]} {calls[:1]}")
    sessions = [l for l in apps if l.startswith("HubSpot,recordings")]
    check(len(sessions) == 2 and sessions[0].endswith(",2") and sessions[1].endswith(",1") and ",600.12," in sessions[0],
          f"HubSpot's calls in two sessions (a 30-minute gap), named as the vendor: {sessions}")
    check(any(l.startswith("Slack,sign-ins,person ") for l in apps) and "@" not in "".join(apps), "sign-ins in the log, people never named")
    check(len(calls) == 4 and "/contacts/{}" in calls[1] and "1001" not in "".join(calls) and "x@co.example" not in "".join(calls),
          f"every call, ids and queries templated out: {calls}")
    check(calls[1].endswith(",sync.py") and "someone" not in "".join(calls), f"the program by file name only: {calls[1]}")
    check(not any(",secret," in l for l in calls + apps), "a system with no terms recorded isn't in the logs")
    bt = open(brief).read() if r.returncode == 0 else ""
    check("`brief.apps.csv`" in bt and "`brief.calls.csv`" in bt and "the high-level log" in bt and "the low-level log" in bt
          and "/contacts/{}" not in bt, "the brief points to both logs without printing them")
    r = subprocess.run(base + ["-f", "ai", "-o", brief, "--recordings", rec_dir], capture_output=True, text=True)
    check(r.returncode == 2 and "--deployment" in r.stderr, f"recordings without the deployment's terms: refused: {r.stderr[-200:]}")
    r = subprocess.run(base + ["-f", "ai", "--sign-ins", os.path.join(d, "signins.jsonl")], capture_output=True, text=True)
    check(r.returncode == 2 and "-o" in r.stderr, "the logs need a place beside the brief: -o")

    md = subprocess.run(base, capture_output=True, text=True).stdout
    check(md.startswith("# Optum Audit: Test Co") and "You could save £530.00 a month (£6,360.00 a year)" in md and "## Renewals coming" in md
          and "## What to do with each tool" in md, f"the document: {md[:400]}")
    check('{"tool"' not in md and "optum audit-report" not in md, "plain sentences, no raw data and no commands, in the person's report")
    check("- **Slack:** you pay for 10 seats and 4 are used. Drop 6 by" in md and "**Asana** (£150.00 a month)" in md
          and "keep HubSpot (the one used most), and move what's in Pipedrive into it" in md, "each action as a sentence, with its amount")
    check("## Tools nobody declared" in md, "nobody declared: shown, since a deployment declares what the company runs")

    # Sign-in times with offsets: normalised to UTC in the applications log; an impossible date left out.
    tz = os.path.join(d, "tz-signins.jsonl")
    with open(tz, "w") as f:
        for t in ("2026-11-24T10:00:00-06:00", "2026-11-24T10:00:00+0530", "2026-11-24T10:00+05", "2026-02-31T10:00:00Z"):
            f.write(json.dumps({"time": t, "user": "u0@co.example", "app": "Slack"}) + "\n")
    tzb = os.path.join(d, "tz", "brief.md")
    os.makedirs(os.path.dirname(tzb))
    r = subprocess.run(base + ["-f", "ai", "-o", tzb, "--sign-ins", tz], capture_output=True, text=True)
    rows = open(os.path.join(d, "tz", "brief.apps.csv")).read().splitlines() if r.returncode == 0 else []
    starts = sorted(l.split(",")[3] for l in rows[1:])
    check(starts == ["2026-11-24T04:30:00.000Z", "2026-11-24T05:00:00.000Z", "2026-11-24T16:00:00.000Z"],
          f"sign-in offsets applied (10:00-06:00 is 16:00Z), an impossible date left out: {starts} {r.stderr[-200:]}")

print("audit report: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
