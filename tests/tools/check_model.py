#!/usr/bin/env python3
"""optum model on the test company against its answer key (tests/fixtures/model/expected.json):
each component's replaceability class, the reasons that matter (what only the webhook does, who
covers the n8n flow, the same invoice fields), weakest-evidence confidence, the workflow (orders as
cases, linked across systems), and staleness when a source file changes.

    check_model.py OPTUM_BINARY PYTHON"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

OPTUM, PY = sys.argv[1], sys.argv[2]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
FIX = os.path.join(ROOT, "tests", "fixtures", "model")
expected = json.load(open(os.path.join(FIX, "expected.json")))
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731

with tempfile.TemporaryDirectory() as d:
    code = os.path.join(d, "company")
    shutil.copytree(os.path.join(ROOT, "testco", "company"), code)
    out = os.path.join(d, "model.json")
    cmd = [OPTUM, "model", code, "--adapter", f"{PY} {os.path.join(ROOT, 'Core', 'adapters', 'n8n', 'optum_n8n.py')}",
           "--recordings", os.path.join(FIX, "recordings"), "--n8n", os.path.join(code, "n8n"),
           "--deployment", os.path.join(ROOT, "testco", "deployment.json"), "-f", "json", "-o", out]
    subprocess.run(cmd, check=True, capture_output=True)
    m = json.load(open(out))
    comps = {c["id"]: c for c in m["components"]}
    for cid, cls in expected["components"].items():
        got = comps.get(cid, {}).get("replaceability", {}).get("class")
        check(got == cls, f"{cid}: expected {cls}, got {got}")
    for sys_name, cls in expected["systems"].items():
        got = next((s["replaceability"]["class"] for s in m["systems"] if s["name"] == sys_name), None)
        check(got == cls, f"system {sys_name}: expected {cls}, got {got}")

    hook = comps["js:payments_webhook.js"]["replaceability"]
    check(any("processing" in u for u in hook["properties"]["functional"]["unique"]),
          "the webhook is essential because only it marks orders paid (status processing)")
    flow = comps["n8n:orders-to-accounting"]["replaceability"]
    check(flow["properties"]["functional"]["covered_by"] == ["py:nightly_sync"], "the n8n flow is covered by the nightly script")
    check(all(x["same_fields"] for x in flow["properties"]["data"]), "the same invoice fields (data equivalence)")
    check(flow["properties"]["behavioural"].startswith("not shown"), "behavioural equivalence is not claimed")
    check(any(e.startswith("mutual with py:nightly_sync") for e in flow["evidence"]), "mutual cover: keep one of the two")
    check(flow["confidence"] in ("inferred", "declared"), "never more certain than the declared deployment")
    cart = comps["n8n:abandoned-cart-reminder"]["replaceability"]
    check(cart["confidence"] == "recorded" and "never ran" in cart["reason"], "the cart flow never ran (recorded)")
    check("anyone needs it" in comps["py:vip_report"]["replaceability"]["reason"], "the report: unknown, and why")

    # Workflows: the orders as cases, each order's steps in time order, linked across systems.
    w = m["workflows"]
    check(w["case"] == "shop orders" and w["cases"] == 2, f"two orders as cases, got {w.get('case')} {w.get('cases')}")
    paths = [v["steps"] for v in w["variants"]]
    want_n8n = ["driver: set status pending", "js:payments_webhook.js: set status processing",
                "n8n:orders-to-accounting: create account.move", "n8n:orders-to-accounting: action_post account.move",
                "n8n:orders-to-accounting: set status completed"]
    want_script = [s.replace("n8n:orders-to-accounting", "py:nightly_sync") for s in want_n8n]
    check(sorted(paths) == sorted([want_n8n, want_script]), f"the two orders' paths: {paths}")
    check(set(w["linked_by"]) == {"own id", "linked record", "text mentioning the order (weaker)"},
          f"links: own ids, the invoice by its ref, posting by the invoice's id; got {w['linked_by']}")
    check(all(t["median_seconds"] >= 0 for t in w["transitions"]), "timings on every transition")

    # Capabilities, matched by what is done to which data (never by names): several implementations
    # of one, partial coverage, and code that matches none left unclassified.
    caps = {c["name"]: {i["component"]: i for i in c["implementations"]} for c in m["capabilities"]}
    check(set(caps.get("billing", {})) == {"n8n:orders-to-accounting", "py:nightly_sync"},
          f"billing: the flow and the script (each creates and posts the regulated invoice); got {sorted(caps.get('billing', {}))}")
    life = caps.get("orders lifecycle", {})
    check(life.get("js:payments_webhook.js", {}).get("covers") == ["sets status processing"] and
          life.get("n8n:orders-to-accounting", {}).get("covers") == ["sets status completed"],
          f"the orders lifecycle, split between the webhook (processing) and the glue (completed); got {life}")
    check(set(caps.get("reporting", {})) == {"py:vip_report"}, "reporting: the VIP report")
    check(set(caps.get("shop → accounting synchronisation", {})) == {"n8n:orders-to-accounting", "py:nightly_sync"},
          "synchronisation shop -> accounting: the flow and the script")
    check(comps["py:common"]["capabilities"] == [] and comps["n8n:abandoned-cart-reminder"]["capabilities"] == [],
          "shared code and the never-run flow match no capability")

    # Pseudonymised recordings (personal data as keyed tokens, as the recorder writes them at a real
    # company) give the same answers: classes, operations, the workflow and its links.
    sys.path.insert(0, os.path.join(ROOT, "testco", "observe"))
    from record import Pseudonymiser
    P = Pseudonymiser(b"test-key-0123456789abcdef0123456")
    pseudo_dir = os.path.join(d, "pseudo")
    os.makedirs(pseudo_dir)
    raw = ""
    for f in os.listdir(os.path.join(FIX, "recordings")):
        with open(os.path.join(FIX, "recordings", f)) as src, open(os.path.join(pseudo_dir, f), "w") as dst:
            for line in src:
                r = json.loads(line)
                raw += line
                r["request"]["body"] = P.apply(r["request"]["body"])
                r["response"]["body"] = P.apply(r["response"]["body"])
                r["query"] = P.apply(r["query"])
                dst.write(json.dumps(r) + "\n")
    check("a@b.c" in raw and "a@b.c" not in open(os.path.join(pseudo_dir, "shop.jsonl")).read(),
          "the fixture has an email, and the pseudonymised copy doesn't")
    out2 = os.path.join(d, "model-pseudo.json")
    subprocess.run([a if a != os.path.join(FIX, "recordings") else pseudo_dir for a in cmd[:-1]] + [out2],
                   check=True, capture_output=True)
    m2 = json.load(open(out2))
    strip = lambda mm: json.dumps({k: v for k, v in mm.items() if k not in ("components", "systems")}, sort_keys=True)  # noqa: E731
    same = lambda cs: [(c["id"], c["replaceability"]["class"], c["replaceability"].get("properties"),  # noqa: E731
                        [(o["system"], o["operation"], o.get("sets_status")) for o in c["operations"]]) for c in cs]
    check(same(m["components"]) == same(m2["components"]), "same classes, properties and operations when pseudonymised")
    check(strip(m) == strip(m2), "same workflows and the rest when pseudonymised")

    # Staleness: change one source file; exactly the conclusions resting on it go stale.
    fresh = subprocess.run([OPTUM, "model", "--check", out], capture_output=True, text=True)
    check(fresh.returncode == 0 and json.loads(fresh.stdout)["stale"] == [], "a fresh model has nothing stale")
    with open(os.path.join(code, "vip_report.py"), "a") as f:
        f.write("# changed\n")
    stale = subprocess.run([OPTUM, "model", "--check", out], capture_output=True, text=True)
    subjects = sorted(s["subject"] for s in json.loads(stale.stdout)["stale"])
    check(stale.returncode == 1 and subjects == ["py:common", "py:vip_report"],
          f"vip_report changed: its conclusion and common's (used by it) go stale, nothing else; got {subjects}")

if fails:
    sys.exit("FAIL:\n  " + "\n  ".join(fails))
print("optum model: answer key matched; reasons, confidence and staleness as expected")
