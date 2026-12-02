#!/usr/bin/env python3
"""optum gate (docs/plans/polish-layer.md §1): the gate as one command. A generated service, Python and
JavaScript, passes (replay not run, and said so). Then each check is made to fail on its
own: the plan changed after generation (plan), a write the plan doesn't have (contracts), the hooks gone, the claim
gone and a migration without its way down (standards), the /health hook still in the source but
dead (caught by running the service: hooks), an email address in a fixture (secrets), a
syntax error (syntax); and a replay report with a case that differs fails, one where every case is
equivalent passes.

    check_gate.py OPTUM_BINARY"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
STORE = os.path.join(ROOT, "Core", "store")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
run = lambda *a: subprocess.run([OPTUM, *a], capture_output=True, text=True)  # noqa: E731

S = "3 of 3 orders"
plan = {"target": "py:sync", "case": "shop orders", "cases": 3, "questions": [], "lifecycle": ["pending", "paid"], "preconditions": [],
        "steps": [{"n": 1, "system": "crm", "operation": "POST /contacts", "label": "the contact", "access": "write",
                   "fields": [{"path": "body.email", "source": {"kind": "copy", "from": "order.email"}, "support": S}]}]}
answers = {"target": "py:sync", "service": "sync", "systems": {"shop": {"kind": "rest", "url_env": "SHOP_URL"}, "crm": {"kind": "rest", "url_env": "CRM_URL"}},
           "case_read": {"system": "shop", "path": "/orders/{}", "why": "the order"},
           "answers": {"trigger": {"event": {"path": "/e", "type": "paid", "case_id": "id", "key": "id"}, "why": "on payment"}}}


def status(out_dir, *extra):
    r = run("gate", out_dir, "--store", STORE, "-f", "json", *extra)
    rep = json.loads(r.stdout) if r.stdout else {}
    return r.returncode, {c["check"]: c for c in rep.get("checks", [])}, rep


with tempfile.TemporaryDirectory() as d:
    pf, af, bench = os.path.join(d, "plan.json"), os.path.join(d, "answers.json"), os.path.join(d, "bench.jsonl")
    json.dump(plan, open(pf, "w"))
    json.dump(answers, open(af, "w"))
    run("audit", "init-test-bench", bench)
    h = run("generate", "--plan", pf, "--hash").stdout.strip()
    run("audit", "approve-test", bench, "--stage", "plan:py:sync", "--step", h, "--reason", "test")
    gen = {}
    for lang in ("python", "js"):
        out = os.path.join(d, lang)
        r = run("generate", "--plan", pf, "--answers", af, "--audit", bench, "--store", STORE, "-o", out, "--test-bench", "--language", lang)
        check(r.returncode == 0, f"generate {lang}: {r.stderr[-300:]}")
        gen[lang] = out
        rc, cs, rep = status(out)
        check(rc == 0 and rep.get("passed") is True, f"{lang}: the generated service passes: {[(k, c['status']) for k, c in cs.items()]}")
        check(cs.get("replay", {}).get("status") == "not run", f"{lang}: replay not run, said so")
        check(cs.get("hooks", {}).get("runtime") == "run", f"{lang}: the hooks were run and probed: {cs.get('hooks')}")
        check(all(cs.get(k, {}).get("status") == "pass" for k in ("plan", "contracts", "standards", "secrets", "security", "provenance", "hooks")),
              f"{lang}: every check passes: {[(k, c['status']) for k, c in cs.items()]}")

    def broken(lang, name):
        dst = os.path.join(d, f"{lang}-{name}")
        shutil.copytree(gen[lang], dst)
        return dst, os.path.join(dst, "service.py" if lang == "python" else "service.js")

    # The plan changed after generation.
    dst, _ = broken("python", "plan")
    p2 = dict(plan, cases=4)
    json.dump(p2, open(os.path.join(dst, "plan.json"), "w"))
    rc, cs, _ = status(dst)
    check(rc == 1 and cs["plan"]["status"] == "fail", f"plan.json not the code's plan: {cs['plan']}")

    # A write the plan doesn't have.
    for lang in ("python", "js"):
        dst, svc = broken(lang, "contracts")
        code = open(svc).read()
        extra = '    call_crm("DELETE", "/contacts/" + str(case_id))\n' if lang == "python" else '  await call_crm("DELETE", "/contacts/" + String(case_id));\n'
        anchor = "    return {\"case\"" if lang == "python" else "  return {"
        check(anchor in code, f"{lang}: anchor for the extra write")
        open(svc, "w").write(code.replace(anchor, extra + anchor, 1))
        rc, cs, _ = status(dst)
        f = cs["contracts"].get("findings", [])
        check(rc == 1 and f and f[0]["operation"] == "DELETE /contacts/{}", f"{lang}: a write no step has: {cs['contracts']}")

    # Standards: the claim gone, a migration's way down gone.
    dst, svc = broken("python", "standards")
    open(svc, "w").write(open(svc).read().replace("PLATFORM.claim(", "PLATFORM.take("))
    for n in os.listdir(os.path.join(dst, "migrations")):
        if n.endswith(".down.sql"):
            os.remove(os.path.join(dst, "migrations", n))
    rc, cs, _ = status(dst)
    missing = [f.get("missing", "") for f in cs["standards"].get("findings", [])]
    check(rc == 1 and any("idempotency" in m for m in missing) and any("way down" in m for m in missing), f"standards: {missing}")

    # The hooks gone.
    dst, svc = broken("python", "hooks")
    open(svc, "w").write(open(svc).read().replace('"/metrics"', '"/stats"'))
    rc, cs, _ = status(dst)
    check(rc == 1 and cs["hooks"]["status"] == "fail" and "/metrics" in json.dumps(cs["hooks"]), f"a hook missing: {cs['hooks']}")

    # A hook in the source but dead: only running the service shows it.
    for lang, live, dead in (("python", 'if self.path == "/health":', 'if self.path == "/health" and False:'),
                             ("js", 'if (req.url === "/health")', 'if (req.url === "/health" && false)')):
        dst, svc = broken(lang, "dead-hook")
        code = open(svc).read()
        check(live in code, f"{lang}: the health route to kill")
        open(svc, "w").write(code.replace(live, dead, 1))
        rc, cs, _ = status(dst)
        check(rc == 1 and cs["hooks"]["status"] == "fail" and "/health" in json.dumps(cs["hooks"]["findings"]),
              f"{lang}: a dead /health, its text still there: {cs['hooks']}")

    # Personal data in a fixture.
    dst, _ = broken("python", "secrets")
    os.makedirs(os.path.join(dst, "fixtures"))
    open(os.path.join(dst, "fixtures", "order.json"), "w").write('{"email": "jane.doe@gmail.com", "ok": "a@example.com"}\n')
    rc, cs, _ = status(dst)
    f = cs["secrets"].get("findings", [])
    check(rc == 1 and len(f) == 1 and f[0]["rule"] == "personal-data" and "jane" not in json.dumps(f), f"an email in a fixture, masked: {f}")

    # A syntax error.
    dst, svc = broken("python", "syntax")
    open(svc, "a").write("\ndef broken(:\n")
    rc, cs, _ = status(dst)
    check(rc == 1 and cs["syntax"]["status"] == "fail", f"a syntax error: {cs['syntax']}")

    # Replay.
    rep_bad = os.path.join(d, "replay-bad.json")
    json.dump({"summary": {"cases": 2, "equivalent": 1, "differs": 1, "not_covered": 0},
               "cases": [{"case": "1", "verdict": "equivalent"}, {"case": "2", "verdict": "differs", "why": "a field"}]}, open(rep_bad, "w"))
    rc, cs, _ = status(gen["python"], "--replay", rep_bad)
    check(rc == 1 and cs["replay"]["status"] == "fail", f"a replay that differs: {cs['replay']}")
    rep_ok = os.path.join(d, "replay-ok.json")
    json.dump({"summary": {"cases": 2, "equivalent": 2, "differs": 0, "not_covered": 0},
               "cases": [{"case": "1", "verdict": "equivalent"}, {"case": "2", "verdict": "equivalent"}]}, open(rep_ok, "w"))
    rc, cs, _ = status(gen["python"], "--replay", rep_ok)
    check(rc == 0 and cs["replay"]["status"] == "pass", f"a replay where every case agrees: {cs['replay']}")

    md = run("gate", gen["python"], "--store", STORE).stdout
    check("**passed**" in md and "| hooks | pass |" in md and "| replay | not run |" in md, "the markdown report")

print("gate: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
