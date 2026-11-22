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
    # The fixture's recordings are from before stage 1: the deployment as declared then (nothing retired yet).
    dep = json.load(open(os.path.join(ROOT, "testco", "deployment.json")))
    for sys_ in dep["systems"].values():
        sys_.pop("retired", None)
    deployment = os.path.join(d, "deployment.json")
    json.dump(dep, open(deployment, "w"))
    cmd = [OPTUM, "model", code, "--adapter", f"{PY} {os.path.join(ROOT, 'Core', 'adapters', 'n8n', 'optum_n8n.py')}",
           "--recordings", os.path.join(FIX, "recordings"), "--n8n", os.path.join(code, "n8n"),
           "--deployment", deployment, "-f", "json", "-o", out]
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
    check(w["case"] == "shop orders" and w["cases"] == 3, f"three orders as cases, got {w.get('case')} {w.get('cases')}")
    paths = [v["steps"] for v in w["variants"]]
    want_n8n = ["driver: set status pending", "js:payments_webhook.js: set status processing",
                "n8n:orders-to-accounting: create account.move", "n8n:orders-to-accounting: action_post account.move",
                "n8n:orders-to-accounting: set status completed"]
    want_script = [s.replace("n8n:orders-to-accounting", "py:nightly_sync") for s in want_n8n]
    want_owned = ["driver: set status pending", "js:payments_webhook.js: set status processing",
                  "owned: create account.move", "owned: action_post account.move"]
    check(sorted(paths) == sorted([want_n8n, want_script, want_owned]), f"the three orders' paths: {paths}")
    check(set(w["linked_by"]) == {"own id", "linked record", "text mentioning the order (weaker)"},
          f"links: own ids, the invoice by its ref, posting by the invoice's id; got {w['linked_by']}")
    check(all(t["median_seconds"] >= 0 for t in w["transitions"]), "timings on every transition")

    # Capabilities, matched by what is done to which data (never by names): several implementations
    # of one, partial coverage, and code that matches none left unclassified.
    caps = {c["name"]: {i["component"]: i for i in c["implementations"]} for c in m["capabilities"]}
    check(set(caps.get("billing", {})) == {"n8n:orders-to-accounting", "py:nightly_sync"},
          f"billing: the flow and the script (each creates and posts the regulated invoice); got {sorted(caps.get('billing', {}))}")
    # Amount agreement as evidence for billing: order 1 and its invoice agree; order 2's invoice
    # (1 x 9.00) is for half the order's 18.00.
    billing = next(c for c in m["capabilities"] if c["name"] == "billing")
    by_impl = {i["component"]: i for i in billing["implementations"]}
    a = by_impl["n8n:orders-to-accounting"]["amounts"]
    check((a["agree"], a["of"], a["disagree"]) == (1, 1, 0) and
          "amounts agree in 1 of 1 cases" in by_impl["n8n:orders-to-accounting"]["evidence"], f"the flow's invoice matches its order: {a}")
    a = by_impl["py:nightly_sync"]["amounts"]
    check((a["agree"], a["of"], a["disagree"]) == (0, 1, 1) and
          a["disagreements"] == [{"case": "2", "case_total": 18.0, "record_amount": 9.0}] and
          "amounts agree in 0 of 1 cases" in by_impl["py:nightly_sync"]["evidence"], f"the script's invoice is half its order: {a}")
    check(m["workflows"]["case_total_field"] == "total", "the order total is the constant numeric field of the order records")
    # Implementations outside the analysed code: the owned service bills order 3, seen only in traffic.
    outside = {o["actor"]: o for o in billing.get("outside_the_code", [])}
    check(set(outside) == {"owned"} and outside["owned"]["who"].startswith("the owned orders service") and outside["owned"]["cases"] == 1 and
          outside["owned"]["covers"] == ["creates account.move per order", "action_post account.move"] and
          outside["owned"]["amounts"]["agree"] == 1, f"the owned service bills outside the code, with who and amounts; got {outside}")
    check("owned" not in by_impl and "driver" not in by_impl, "outside actors are not listed among implementations")
    life_out = next(c for c in m["capabilities"] if c["name"] == "orders lifecycle").get("outside_the_code", [])
    check([o["actor"] for o in life_out] == ["driver"], f"the driver places orders (sets status pending), outside the code; got {life_out}")
    life = caps.get("orders lifecycle", {})
    check(life.get("js:payments_webhook.js", {}).get("covers") == ["sets status processing"] and
          life.get("n8n:orders-to-accounting", {}).get("covers") == ["sets status completed"],
          f"the orders lifecycle, split between the webhook (processing) and the glue (completed); got {life}")
    check(set(caps.get("reporting", {})) == {"py:vip_report"}, "reporting: the VIP report")
    check(set(caps.get("shop → accounting synchronisation", {})) == {"n8n:orders-to-accounting", "py:nightly_sync"},
          "synchronisation shop -> accounting: the flow and the script")
    check(comps["py:common"]["capabilities"] == [] and comps["n8n:abandoned-cart-reminder"]["capabilities"] == [],
          "shared code and the never-run flow match no capability")

    # Simplicity, measured (docs/simplicity.md): the figures a stage is reported by, each with its
    # evidence and inputs. Checked per known part, so new company code adds to them without breaking this.
    simp = m["simplicity"]
    fig = {f["name"]: f for f in simp["figures"]}
    for name, want in expected["simplicity"]["evidence"].items():
        check(fig.get(name, {}).get("evidence") == want, f"{name}: evidence {want}, got {fig.get(name, {}).get('evidence')}")
    check(all(f["inputs"] for f in simp["figures"]), "every figure lists the inputs it rests on")
    sp = simp["services_paid_for"]
    used = {p["system"]: p["used"] for p in sp["paid"]}
    for name, was_used in expected["simplicity"]["paid"].items():
        check(used.get(name) == was_used, f"paid for: {name} used={was_used}, got {used.get(name)}")
    check({"crm", "marketing", "payments"} <= {u["system"] for u in sp["paid_but_unused"]},
          f"paid for but unused in the fixture's window: crm, marketing, payments; got {sp['paid_but_unused']}")
    check(fig["services paid for but unused"]["value"] == len(sp["paid_but_unused"]), "the unused figure counts the list")
    check("hooks" not in used, "the company's own webhook container is not a subscription")
    glue = simp["lines_of_glue"]
    lines = {c["component"]: c["lines"] for c in glue["components"]}
    nodes = {c["component"]: c["nodes"] for c in glue["flows"]}
    for cid, n in expected["simplicity"]["glue_lines"].items():
        check(lines.get(cid) == n, f"glue: {cid} {n} lines, got {lines.get(cid)}")
    for cid, n in expected["simplicity"]["glue_nodes"].items():
        check(nodes.get(cid) == n, f"glue: {cid} {n} nodes, got {nodes.get(cid)}")
    check("py:vip_report" not in lines and "py:common" not in lines,
          "the report (one system) isn't glue, and common, which it shares, isn't counted")
    check([c["component"] for c in glue["shared_code_not_counted"]] == ["py:common"], "common: shared with the report")
    check("js:payments_webhook.js" not in lines,
          "the webhook calls only the shop, and the fixture has no traffic sent to it: not glue here")
    check(glue["value"] == sum(lines.values()) and fig["lines of glue"]["value"] == glue["value"]
          and glue["flow_nodes"] == sum(nodes.values()), "the totals are the sums of their parts")
    integ = simp["integrations"]
    pairs = {(p["component"], p["system"]) for p in integ["pairs"]}
    check({("n8n:orders-to-accounting", "shop"), ("n8n:orders-to-accounting", "accounting"), ("py:nightly_sync", "shop"),
           ("py:nightly_sync", "accounting"), ("js:payments_webhook.js", "shop"), ("py:vip_report", "shop")} <= pairs,
          f"integrations observed in the fixture; got {sorted(pairs)}")
    check(("n8n:abandoned-cart-reminder", "marketing") in {(p["component"], p["system"]) for p in integ["static_only"]},
          "the cart flow's marketing call is in the code only")
    observed_paths = {(p["from"], p["to"]) for p in integ["data_paths"]["paths"] if p["observed"]}
    check({("shop", "accounting"), ("accounting", "shop")} <= observed_paths, f"data paths: got {observed_paths}")
    kept = simp["places_a_customer_is_kept"]
    check(kept["by_system"] == {"shop": 1} and kept["people"] == 1 and kept["max"] == 1 and kept["withheld"]["values"] == 0,
          f"one customer (a@b.c), kept in the shop only; got {kept}")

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
    strip = lambda mm: json.dumps({k: v for k, v in mm.items() if k not in ("components", "systems", "simplicity")}, sort_keys=True)  # noqa: E731
    same = lambda cs: [(c["id"], c["replaceability"]["class"], c["replaceability"].get("properties"),  # noqa: E731
                        [(o["system"], o["operation"], o.get("sets_status")) for o in c["operations"]]) for c in cs]
    check(same(m["components"]) == same(m2["components"]), "same classes, properties and operations when pseudonymised")
    check(strip(m) == strip(m2), "same workflows and the rest when pseudonymised")
    figures = lambda mm: {f["name"]: f["value"] for f in mm["simplicity"]["figures"]}  # noqa: E731
    check(figures(m) == figures(m2), f"the same simplicity figures when pseudonymised: {figures(m)} vs {figures(m2)}")
    check(m2["simplicity"]["places_a_customer_is_kept"]["people"] == 1, "the customer is followed by its token")

    # Staleness: change one source file; exactly the conclusions resting on it go stale.
    fresh = subprocess.run([OPTUM, "model", "--check", out], capture_output=True, text=True)
    check(fresh.returncode == 0 and json.loads(fresh.stdout)["stale"] == [], "a fresh model has nothing stale")
    with open(os.path.join(code, "vip_report.py"), "a") as f:
        f.write("# changed\n")
    stale = subprocess.run([OPTUM, "model", "--check", out], capture_output=True, text=True)
    subjects = sorted(s["subject"] for s in json.loads(stale.stdout)["stale"])
    # The glue figures and integrations rest on every component's code (each component is classed
    # as glue or not, and its traffic attributed through its endpoints); services paid for and the
    # customer figures don't read code at all.
    check(stale.returncode == 1 and subjects == ["py:common", "py:vip_report", "simplicity: glue automation flow nodes",
                                                 "simplicity: glue components", "simplicity: integrations",
                                                 "simplicity: lines of glue", "simplicity: system-to-system data paths"],
          f"vip_report changed: its conclusion, common's (used by it) and the figures resting on code go stale, "
          f"nothing else; got {subjects}")

if fails:
    sys.exit("FAIL:\n  " + "\n  ".join(fails))
print("optum model: answer key matched; reasons, confidence and staleness as expected")
