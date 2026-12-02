#!/usr/bin/env python3
"""Make and Zapier exports read as glue (docs/plans/end-goal-gaps.md, gap 7.2), through their adapters
(Core/adapters/make, Core/adapters/zapier), beside the company's code:
- a Make blueprint: the scenario a program, each module a step, the router's two routes each
  continuing from it; the webhook the trigger; HTTP modules on the same `http:` nodes the code
  frontends use (the Python script and the scenario share crm.example.com/api/notes); a table a
  store; HubSpot and Google Sheets as SaaS; Make's own modules (the router, the response) touch
  nothing;
- a Zapier export: each zap a program; steps chained by parent_id ("nodes") and by order ("steps");
  the first read the trigger (Webhooks' catch hook a webhook, QuickBooks' a poll); a search reads,
  a write sends; Filter is logic; a table a store;
- diagnose counts them as glue, with their steps as flow nodes.

    check_glue_exports.py OPTUM_BINARY PYTHON"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM, PY = sys.argv[1], sys.argv[2]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
FIX = os.path.join(ROOT, "tests", "fixtures", "glue-exports")
MAKE = f"{PY} {os.path.join(ROOT, 'Core', 'adapters', 'make', 'optum_make.py')}"
ZAP = f"{PY} {os.path.join(ROOT, 'Core', 'adapters', 'zapier', 'optum_zapier.py')}"
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731

with tempfile.TemporaryDirectory() as d:
    out = os.path.join(d, "g.json")
    r = subprocess.run([OPTUM, "graph", FIX, "-q", "--adapter", MAKE, "--adapter", ZAP, "-o", out], capture_output=True, text=True)
    check(r.returncode == 0, f"graph: {r.stderr[-400:]}")
    g = json.load(open(out))
    nodes = {n["id"]: n for n in g["nodes"]}
    idx = [n["id"] for n in g["nodes"]]
    edges = {(idx[e["from"]] if isinstance(e["from"], int) else e["from"], idx[e["to"]] if isinstance(e["to"], int) else e["to"], e["kind"]) for e in g["edges"]}

    # Make.
    prog = "make:orders-to-crm"
    check(nodes.get(prog, {}).get("kind") == "program", f"the scenario is a program: {sorted(k for k in nodes if k.startswith('make:'))[:3]}")
    steps = sorted(k for k in nodes if k.startswith(prog + "/"))
    check(len(steps) == 8, f"eight modules, eight steps: {steps}")
    s = lambda i, m: f"{prog}/{i} {m}"  # noqa: E731
    check(nodes[s(1, "gateway:CustomWebHook")]["attrs"].get("trigger") == "webhook", "the webhook is the trigger")
    check((s(3, "builtin:BasicRouter"), s(4, "hubspotcrm:createContact"), "triggers") in edges
          and (s(3, "builtin:BasicRouter"), s(6, "postgres:insertIntoTable"), "triggers") in edges, "each route continues from the router")
    check((s(4, "hubspotcrm:createContact"), s(5, "google-sheets:addRow"), "triggers") in edges, "a route's modules in order")
    check((s(2, "http:ActionSendData"), "http:shop.example.com/api/orders/{}", "reads") in edges, "an HTTP GET with a mapped id reads a templated endpoint")
    check((s(7, "http:ActionSendData"), "http:crm.example.com/api/notes", "sends_to") in edges, "an HTTP POST sends")
    check((s(6, "postgres:insertIntoTable"), "sql:order_log", "writes") in edges, "a table: a store, written")
    check((s(4, "hubspotcrm:createContact"), "saas:hubspotcrm", "sends_to") in edges and (s(5, "google-sheets:addRow"), "saas:google-sheets", "sends_to") in edges,
          "apps as SaaS")
    check(not any(a == s(3, "builtin:BasicRouter") and k != "triggers" for a, _, k in edges), "the router touches nothing outside")

    # Zapier.
    z1, z2 = "zapier:9001", "zapier:9002"
    check(nodes.get(z1, {}).get("name") == "New invoice to Slack" and nodes.get(z2, {}).get("kind") == "program", "each zap a program")
    check(nodes[f"{z1}/11 quickbooks.invoice"]["attrs"].get("trigger") == "poll", "QuickBooks' new invoice: a polling trigger")
    check(nodes[f"{z2}/21 webhooks.hook_v2"]["attrs"].get("trigger") == "webhook", "the catch hook: a webhook trigger")
    check((f"{z1}/11 quickbooks.invoice", f"{z1}/12 filter.filter", "triggers") in edges and (f"{z1}/13 hubspot.find_contact", f"{z1}/14 slack.channel_message", "triggers") in edges,
          "nodes chained by parent_id")
    check((f"{z2}/21 webhooks.hook_v2", f"{z2}/22 webhooks.post", "triggers") in edges and (f"{z2}/23 postgresql.new_row", f"{z2}/24 googlesheets.add_row", "triggers") in edges,
          "steps chained by order")
    check((f"{z1}/11 quickbooks.invoice", "saas:quickbooks", "reads") in edges and (f"{z1}/13 hubspot.find_contact", "saas:hubspot", "reads") in edges, "a trigger and a search read")
    check((f"{z1}/14 slack.channel_message", "saas:slack", "sends_to") in edges, "a write sends")
    check(not any(a == f"{z1}/12 filter.filter" and k != "triggers" for a, _, k in edges), "Filter is logic")
    check((f"{z2}/22 webhooks.post", "http:crm.example.com/api/notes", "sends_to") in edges, "Webhooks' POST on the shared http node")
    check((f"{z2}/23 postgresql.new_row", "sql:leads", "writes") in edges, "a table: a store")

    # Shared with the code.
    callers = {a for a, b, k in edges if b == "http:crm.example.com/api/notes"}
    check(any(c.startswith("py:") for c in callers) and any(c.startswith("make:") for c in callers) and any(c.startswith("zapier:") for c in callers),
          f"code, Make and Zapier share one node for one API: {sorted(callers)}")

    # Diagnose: glue, flow steps counted.
    r = subprocess.run([OPTUM, "diagnose", FIX, "-q", "-f", "json", "--adapter", MAKE, "--adapter", ZAP], capture_output=True, text=True)
    check(r.returncode == 0, f"diagnose: {r.stderr[-300:]}")
    dg = json.loads(r.stdout or "{}")
    text = json.dumps(dg)
    check("make:orders-to-crm" in text and "zapier:9001" in text, "diagnose sees the scenario and the zaps")

print("glue exports: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
