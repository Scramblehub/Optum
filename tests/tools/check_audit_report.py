#!/usr/bin/env python3
"""optum audit-report: Optum Audit as one document (docs/plans/end-goal-gaps.md, gap 4). From a real
optum discover run (Slack with unused seats, Asana nobody uses, a second CRM beside HubSpot) and a
model (a paid system nothing called, glue that could go, billing done twice): the stages, cheapest to
act on first, each with its saving and basis; the total, with no tool counted twice; the renewals
calendar; the tools nobody declared; and a paid system with no known cost reported without a guessed
figure.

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
    with open(os.path.join(d, "card.csv"), "w") as f:
        f.write("date,merchant,amount,currency\n")
        for m in ("09", "10", "11"):
            f.write(f"2026-{m}-05,Slack,400,GBP\n2026-{m}-07,Asana,150,GBP\n2026-{m}-09,Pipedrive,60,GBP\n")
        f.write("2025-12-20,HubSpot,3600,GBP\n2024-12-20,HubSpot,3600,GBP\n")
    json.dump({"Slack": {"paid": 10, "basis": "admin API"}}, open(os.path.join(d, "seats.json"), "w"))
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
    check(st.get("right-size seats", {}).get("monthly_saving") == 240.0, f"Slack's 6 unused seats: {st.get('right-size seats')}")
    cancel = {i["tool"]: i for i in st.get("cancel what isn't used", {}).get("items", [])}
    check(cancel.get("Asana", {}).get("monthly") == 150.0, f"Asana: paid, nobody signed in: {cancel}")
    check("forms" in cancel and cancel["forms"]["monthly"] is None and "no cost found" in cancel["forms"]["basis"],
          f"forms: paid, nothing called it; no cost found, none guessed: {cancel.get('forms')}")
    cons = st.get("consolidate tools doing the same job", {}).get("items", [{}])[0]
    check(cons.get("keep") == "HubSpot" and cons.get("drop") == ["Pipedrive"] and cons.get("monthly") == 60.0, f"two CRMs: keep the one in use: {cons}")
    glue = st.get("retire the glue that could go", {})
    check(glue.get("monthly_saving") is None and [i["component"] for i in glue.get("items", [])] == ["py:nightly_sync"],
          f"the glue that could go: no bill claimed for it: {glue}")
    check(rep.get("summary", {}).get("potential_monthly_saving") == 450.0 and rep["summary"]["potential_yearly_saving"] == 5400.0,
          f"240 + 150 + 60, each tool once: {rep.get('summary')}")
    check([x["tool"] for x in rep.get("renewals", [])] == ["Slack", "Asana", "Pipedrive", "HubSpot"], f"renewals in the next 90 days, in order: {rep.get('renewals')}")
    check(set(rep.get("undeclared", [])) == {"Slack", "Asana", "Pipedrive"}, f"nobody declared: {rep.get('undeclared')}")
    check([o["capability"] for o in rep.get("overlap", [])] == ["billing"], f"billing done twice: {rep.get('overlap')}")
    md = subprocess.run(base, capture_output=True, text=True).stdout
    check(md.startswith("# Optum Audit: Test Co") and "Potential saving: 450" in md and "## Renewals coming" in md, "the document")

print("audit report: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
