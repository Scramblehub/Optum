#!/usr/bin/env python3
"""optum discover: the SaaS a company pays for and uses, declared or not (docs/plans/end-goal-gaps.md,
gap 2). From an Okta-style sign-in log, a card export, the egress host list, seat counts and an HR
team list: each tool's cost and cadence (monthly, yearly) and its next renewal, its users and active
users by team, its unused seats and their cost; the tools the deployment doesn't declare; merchants and
apps the catalog doesn't know, to check. No person's identity appears in the output.

    check_discover.py OPTUM_BINARY"""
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
    users = [f"user{i}@company.example" for i in range(6)]
    with open(os.path.join(d, "okta.jsonl"), "w") as f:
        for i, u in enumerate(users):  # 4 signed in this month, 2 last in August
            day = "2026-11-20" if i < 4 else "2026-08-02"
            f.write(json.dumps({"published": f"{day}T09:00:00Z", "actor": {"alternateId": u}, "target": [{"displayName": "Slack"}]}) + "\n")
        f.write(json.dumps({"published": "2026-11-25T09:00:00Z", "actor": {"alternateId": users[0]}, "target": [{"displayName": "HubSpot CRM"}]}) + "\n")
        f.write(json.dumps({"published": "2026-11-25T09:00:00Z", "actor": {"alternateId": users[1]}, "target": [{"displayName": "AcmeWiki"}]}) + "\n")
    with open(os.path.join(d, "card.csv"), "w") as f:
        f.write("Date,Merchant,Amount,Currency\n")
        for m in ("09", "10", "11"):
            f.write(f"2026-{m}-05,SLACK TECHNOLOGIES,400.00,GBP\n")
        f.write("2025-03-01,\"HUBSPOT, INC.\",3600.00,GBP\n2026-03-01,\"HUBSPOT, INC.\",3600.00,GBP\n")
        f.write("2026-11-14,NOTION LABS,96.00,GBP\n")
        f.write("2026-11-15,Joe's Coffee,4.50,GBP\n")
    open(os.path.join(d, "hosts.txt"), "w").write("api.openai.com\nhooks.slack.com\nexample.org\n")
    json.dump({"Slack": {"paid": 10, "basis": "admin API, 2026-11-30"}}, open(os.path.join(d, "seats.json"), "w"))
    json.dump({u: ("Sales" if i % 2 else "Support") for i, u in enumerate(users)}, open(os.path.join(d, "people.json"), "w"))
    json.dump({"systems": {"crm": {"vendor": "HubSpot"}, "shop": {}}}, open(os.path.join(d, "dep.json"), "w"))
    base = [OPTUM, "discover", "--catalog", CATALOG, "--sign-ins", os.path.join(d, "okta.jsonl"), "--expenses", os.path.join(d, "card.csv"),
            "--hosts", os.path.join(d, "hosts.txt"), "--seats", os.path.join(d, "seats.json"), "--people", os.path.join(d, "people.json"),
            "--deployment", os.path.join(d, "dep.json"), "--as-of", "2026-11-30"]
    r = subprocess.run(base + ["-f", "json"], capture_output=True, text=True)
    check(r.returncode == 0, f"optum discover: {r.stderr[-300:]}")
    out = r.stdout if r.returncode == 0 else "{}"
    rep = json.loads(out)
    t = {x["vendor"]: x for x in rep.get("tools", [])}
    s = t.get("Slack", {})
    check(s.get("cost", {}).get("cadence") == "monthly" and s["cost"]["monthly"] == 400.0 and s["cost"]["next_renewal"] == "2026-12-05",
          f"Slack: monthly, 400, renewing on the 5th: {s.get('cost')}")
    check(s.get("users", {}).get("seen") == 6 and s["users"]["active"] == 4, f"Slack: 6 users, 4 active: {s.get('users')}")
    check(s.get("users", {}).get("by_team") == {"Sales": {"users": 3, "active": 2}, "Support": {"users": 3, "active": 2}}, f"by team: {s.get('users', {}).get('by_team')}")
    check(s.get("seats", {}).get("unused") == 6 and s["seats"]["unused_monthly"] == 240.0, f"Slack: 6 of 10 seats unused, 240 a month: {s.get('seats')}")
    check(set(s.get("seen_in", [])) == {"sign-ins", "expenses", "egress"} and not s.get("declared"), f"Slack: seen everywhere, not declared: {s}")
    h = t.get("HubSpot", {})
    check(h.get("declared") and h.get("cost", {}).get("cadence") == "yearly" and h["cost"]["monthly"] == 300.0 and h["cost"]["next_renewal"] == "2027-03-01",
          f"HubSpot: declared, yearly, 300 a month, renewing in March: {h}")
    n = t.get("Notion", {})
    check(n.get("cost", {}).get("monthly") is None and "one charge" in n.get("cost", {}).get("cadence", ""), f"Notion: one charge can't say how often: {n.get('cost')}")
    check(t.get("OpenAI", {}).get("seen_in") == ["egress"], f"OpenAI: only the software talks to it: {t.get('OpenAI')}")
    check(rep.get("summary", {}).get("undeclared") == 3, f"3 tools nobody declared (Slack, Notion, OpenAI): {rep.get('summary')}")
    unknown = {u.get("merchant") or u.get("app") for u in rep.get("unknown", [])}
    check({"Joe's Coffee", "AcmeWiki"} <= unknown, f"what the catalog doesn't know, to check: {unknown}")
    check(not any(u in out for u in users), "no person's identity in the output")
    check(h.get("path") == "build" and "records" in h.get("path_detail", {}), f"HubSpot: a CRM, a build, with what to build: {h.get('path')}")
    check(s.get("path") == "keep" and "integrate" in s.get("path_detail", {}), f"Slack: chat, kept, with how to connect it: {s.get('path')}")
    check(t.get("OpenAI", {}).get("path") == "consolidate", "OpenAI: AI subscriptions are consolidated")
    md = subprocess.run(base, capture_output=True, text=True).stdout
    check("# SaaS discovered" in md and "**no**" in md, "the report")

print("discover: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
