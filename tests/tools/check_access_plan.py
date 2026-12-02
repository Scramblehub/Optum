#!/usr/bin/env python3
"""optum access-plan (docs/plans/access-and-permissions.md, item 2): the access Optum asks for, per phase,
from the deployment and the stage's generated services. On the test company's orders service: seven
phases, one identity each; observing leaves out a system whose terms forbid it, and one with none
recorded (fail closed), saying which; retired systems get nothing; the switch is on what runs the target, with two
approvals because it writes a regulated record; each run account has exactly the operations its plan
and answers use (the tax lookup a read, the partner create a write), nothing else on the system; and
the plan says it is a proposal. A service whose target nothing in the deployment runs is named.

    check_access_plan.py OPTUM_BINARY"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731

dep = json.load(open(os.path.join(ROOT, "testco", "deployment.json")))
dep["systems"]["marketing"]["terms"] = {"observe": "forbidden", "export": "allowed", "probe": "forbidden"}
dep["systems"]["shop"]["terms"] = {"observe": "allowed", "export": "allowed", "probe": "forbidden"}
del dep["systems"]["crm"]["terms"]  # nobody has read its terms: it isn't observed either (fail closed)

with tempfile.TemporaryDirectory() as d:
    depf = os.path.join(d, "deployment.json")
    json.dump(dep, open(depf, "w"))
    svc = os.path.join(ROOT, "testco", "generated", "orders")
    r = subprocess.run([OPTUM, "access-plan", depf, "--service", svc, "--stage", "stage 2", "-f", "json"], capture_output=True, text=True)
    check(r.returncode == 0, f"access-plan: {r.stderr[-300:]}")
    p = json.loads(r.stdout or "{}")
    ph = {x["name"]: x for x in p.get("phases", [])}
    check(list(ph) == ["read", "observe", "analyse", "rehearse", "change", "run", "fix"], f"seven phases: {list(ph)}")
    check(len({x["identity"] for x in p["phases"]}) == 7, "one identity per job")
    check(p.get("status", "").startswith("proposed") and "creates no identity" in p["status"], "a proposal: Optum creates nothing")

    observed = {g["system"] for g in ph["observe"]["grants"]}
    check("marketing" not in observed and "crm" not in observed and sorted(p.get("withheld", [])) == ["crm", "marketing"],
          f"terms forbid observing marketing, and crm's aren't recorded: both left out: {observed} {p.get('withheld')}")
    check("shop" in observed and not any("for shop" in n for n in ph["observe"]["notes"]), "shop's terms allow it")
    check(any(n.startswith("left out: crm (no terms recorded") for n in ph["observe"]["notes"]), "a system with no terms recorded is left out, and why")
    check(not observed & {"automation", "hooks", "sheets", "forms"}, f"retired systems get nothing: {observed}")
    check(ph["analyse"]["grants"] == [] and "no network" in ph["analyse"]["notes"][0], "analysis: no network")
    check({g["system"] for g in ph["rehearse"]["grants"]} == {"accounting", "shop"}, f"rehearse: what the stage touches: {ph['rehearse']['grants']}")

    sw = ph["change"]["grants"]
    check(len(sw) == 1 and sw[0]["switch"] == "n8n:orders-to-accounting" and sw[0]["on"] == "automation" and sw[0]["approvals"] == 2,
          f"the switch, on what runs it, two approvals (a regulated write): {sw}")

    run = {g["system"]: {o["operation"]: o["access"] for o in g["operations"]} for g in ph["run"]["grants"]}
    check(run.get("shop") == {"GET /wp-json/wc/v3/orders/{}": "read", "PUT /wp-json/wc/v3/orders/{}": "write"}, f"shop: exactly its two operations: {run.get('shop')}")
    acc = run.get("accounting", {})
    check(acc.get("rpc account.tax.search") == "read" and acc.get("rpc res.partner.create") == "write" and acc.get("rpc account.move.create") == "write",
          f"accounting: the answers' lookup and create, the plan's writes: {acc}")
    check(len(acc) == 6, f"accounting: nothing beyond them: {sorted(acc)}")
    check(all(g["account"].startswith("orders-generated@") for g in ph["run"]["grants"]), "one account per service per system")

    # A target nothing in the deployment runs.
    other = os.path.join(d, "svc")
    shutil.copytree(svc, other)
    plan = json.load(open(os.path.join(other, "plan.json")))
    plan["target"] = "go:billing"
    json.dump(plan, open(os.path.join(other, "plan.json"), "w"))
    p2 = json.loads(subprocess.run([OPTUM, "access-plan", depf, "--service", other, "-f", "json"], capture_output=True, text=True).stdout)
    ch = [x for x in p2["phases"] if x["name"] == "change"][0]
    check(ch["grants"][0]["on"] is None and any("doesn't say what runs it" in n for n in ch["notes"]), f"an unknown runner is named: {ch}")

    md = subprocess.run([OPTUM, "access-plan", depf, "--service", svc], capture_output=True, text=True).stdout
    check("## 5. change: `optum-operator`" in md and "two people approve" in md, "the markdown")

print("access plan: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
