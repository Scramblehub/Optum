#!/usr/bin/env python3
"""Stage 2 of the test company's unification: the shared spreadsheet and the forms tool, with the
glue around them, replaced by the owned lists service (docs/plans/phase3.md, "Each stage, in five
steps"). Same steps, approvals and audit as stage 1 (stages/stage1.py).

    python3 testco/stages/stage2.py import      # the tools' records moved in by identity (optum link), once
    python3 testco/stages/stage2.py shadow      # the form posts to both; the old tools count
    python3 testco/stages/stage2.py day [--seed N] [--signups 8] [--notes 3] [--orders 4]   # a business day, glue included
    python3 testco/stages/stage2.py reconcile   # the owned service's shadow work against what the old glue did
    python3 testco/stages/stage2.py switch      # the owned service counts (needs a clean reconcile and approval)
    python3 testco/stages/stage2.py fallback    # back to the old tools, nothing lost (the rehearsed switch-back)
    python3 testco/stages/stage2.py retire      # the tools' data archived, the tools and their glue stopped
    python3 testco/stages/stage2.py check       # the checks every step must pass
    python3 testco/stages/stage2.py resend-failed   # sign-ups the form saw fail, sent again (same submission id)
    python3 testco/stages/stage2.py measure     # sign-up to CRM contact, old glue against owned service
    python3 testco/stages/stage2.py approve switch --by NAME --by NAME
    python3 testco/stages/stage2.py switch --test-bench   # the test bench's automated approver instead (test company only)
    python3 testco/stages/stage2.py audit | status

Two people approve switch and retire: the stage moves where customers' personal data is kept.

Checks (exit 1 on any failure):
  leads      every sign-up kept (in the forms tool or the owned service) and its person exactly one CRM
             contact, existing customers included (never a second contact)
  vips       the VIP list where it's kept now equals the shop's customers with 5+ completed orders,
             with every note staff wrote
  identity   the import linked records by identity: precision against the ground truth >= 99%
  regulated  the fingerprinted tax documents unchanged
  contract   the owned service uses the CRM the way the old glue did: no write the glue never made,
             the same contact fields (from the recordings)
Run from the repo root, with the test company up. State: testco/data/stage2/.
"""
import argparse
import collections
import datetime
import getpass
import json
import os
import subprocess
import sys
import tempfile
import urllib.parse
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
TESTCO = os.path.dirname(HERE)
DATA = os.path.join(TESTCO, "data")
STATE = os.path.join(DATA, "stage2")
sys.path.insert(0, TESTCO)
sys.path.insert(0, HERE)
from stage1 import check_regulated, compose, optum_binary  # noqa: E402

AUDIT = os.path.join(STATE, "harness-audit.jsonl")
# The test bench's automated approver writes only into a log declared as a test-bench log; its
# approvals count only when a step is run with --test-bench (testco/README.md, "The test bench").
BENCH = os.path.join(STATE, "bench-audit.jsonl")
TEST_BENCH = "--test-bench" in sys.argv
if TEST_BENCH:
    sys.argv.remove("--test-bench")
APPROVERS = 2
OWNED = "http://127.0.0.1:7200"
OWNED_INTERNAL = "http://owned-lists.testco.internal:7200"
SHEETS, FORMS, CRM, SHOP = "http://127.0.0.1:8484/api", "http://127.0.0.1:8086/api/v2", "http://127.0.0.1:8090/api/v1", \
    "http://127.0.0.1:8080/wp-json/wc/v3"
HARNESS = {"X-Optum-Harness": "testco"}  # our checks aren't the company's traffic
CRM_AUTH = ("admin", "testcoCrmApiPassword00")
SHOP_AUTH = ("admin", "testcoShopApiPassword00")


def tokens():
    return json.load(open(os.path.join(DATA, "tool_tokens.json")))


def http(method, url, body=None, headers=None, auth=None):
    h = {**HARNESS, **(headers or {})}
    if auth:
        import base64
        h["Authorization"] = "Basic " + base64.b64encode(f"{auth[0]}:{auth[1]}".encode()).decode()
    data = None
    if body is not None:
        data = json.dumps(body).encode()
        h["Content-Type"] = "application/json"
    with urllib.request.urlopen(urllib.request.Request(url, data, h, method=method), timeout=300) as r:
        return json.loads(r.read() or b"null")


def grist(path):
    t = tokens()["sheets"]
    return http("GET", f"{SHEETS}/docs/{t['doc']}/tables/{path}", headers={"Authorization": "Bearer " + t["key"]})["records"]


def nocodb_all():
    t, out, offset = tokens()["forms"], [], 0
    while True:
        page = http("GET", f"{FORMS}/tables/{t['table']}/records?limit=200&offset={offset}&sort=Id",
                    headers={"xc-token": t["token"]})
        out += page["list"]
        if page["pageInfo"].get("isLastPage", True):
            return out
        offset += 200


def shop_all(path, **params):
    out, page = [], 1
    while True:
        q = urllib.parse.urlencode({"per_page": 100, "page": page, **params})
        batch = http("GET", f"{SHOP}/{path}?{q}", auth=SHOP_AUTH)
        if not batch:
            return out
        out += batch
        page += 1


def crm_contacts(email):
    q = urllib.parse.urlencode({"select": "id,firstName,lastName,emailAddress,description", "where[0][type]": "equals",
                                "where[0][attribute]": "emailAddress", "where[0][value]": email})
    return http("GET", f"{CRM}/Contact?{q}", auth=CRM_AUTH)["list"]


def norm(email):
    return (email or "").strip().lower()


def count(v):
    """An order count as a number: a spreadsheet cell holds "13" as text as often as 13."""
    try:
        return int(float(v))
    except (TypeError, ValueError):
        return None


def optum_audit(*args):
    return subprocess.run([optum_binary(), "audit", *args], capture_output=True, text=True)


def audit(action, **detail):
    out = optum_audit("append", AUDIT, "--actor", f"stage-harness ({getpass.getuser()})", "--action", action,
                      "--subject", "stage2", "--detail", json.dumps(detail))
    if out.returncode:
        sys.exit(f"audit log: {out.stderr.strip()}")


def require_approval(step):
    if TEST_BENCH:
        if not os.path.exists(BENCH):
            optum_audit("init-test-bench", BENCH)
        seen = {}
        check(seen)
        optum_audit("approve-test", BENCH, "--stage", "stage2", "--step", step,
                    "--reason", "test company: every check green and reconcile clean, as shown: " + json.dumps(seen))
        out = optum_audit("use-approval", BENCH, "--stage", "stage2", "--step", step, "--approvers", str(APPROVERS),
                          "--actor", f"stage-harness ({getpass.getuser()})", "--test-bench")
        audit("test_bench_approval", step=step, ok=out.returncode == 0)
    else:
        out = optum_audit("use-approval", AUDIT, "--stage", "stage2", "--step", step, "--approvers", str(APPROVERS),
                          "--actor", f"stage-harness ({getpass.getuser()})")
    if out.returncode:
        audit("refused", step=step, reason=(out.stderr or out.stdout).strip())
        sys.exit(f"not running {step}: {(out.stderr or out.stdout).strip()}\n"
                 f"  approve it: python3 testco/stages/stage2.py approve {step} --by NAME --by NAME")
    print((out.stdout or "").strip())


def state():
    path = os.path.join(STATE, "state.json")
    return json.load(open(path)) if os.path.exists(path) else {"steps": []}


def record(step, **info):
    s = state()
    s["steps"].append({"step": step, "at": datetime.datetime.now().isoformat(timespec="seconds"), **info})
    s["current"] = step
    json.dump(s, open(os.path.join(STATE, "state.json"), "w"), indent=1)


def set_routes(mode, form_urls, notes_target, glue):
    """Where the website form posts, where staff keep VIP notes, which service counts, and whether the
    company's sheets and forms scripts are still scheduled."""
    open(os.path.join(STATE, "mode"), "w").write(mode + "\n")
    open(os.path.join(DATA, "form_endpoints"), "w").write("\n".join(form_urls) + "\n")
    open(os.path.join(DATA, "vip_notes_target"), "w").write(notes_target + "\n")
    open(os.path.join(STATE, "glue"), "w").write(("scheduled" if glue else "off") + "\n")
    open(os.path.join(STATE, "followers"), "w").write("on\n")


def glue_scheduled():
    try:
        return open(os.path.join(STATE, "glue")).read().strip() == "scheduled"
    except OSError:
        return True


def old_form_url():
    return f"http://forms.testco.internal:8086/api/v2/public/shared-view/{tokens()['forms']['form']}/rows"


# ---------------------------------------------------------------------------------------- import

def export_sources(folder):
    """Each tool's people as {tool, records}: the shape `optum link` reads."""
    vips = [{"id": r["id"], "email": r["fields"].get("email"), "first_name": r["fields"].get("first_name"),
             "last_name": r["fields"].get("last_name"), "notes": r["fields"].get("notes"), "orders": r["fields"].get("orders")}
            for r in grist("VIPs/records")]
    responses = [{"id": r["Id"], "email": r.get("email"), "first_name": r.get("first_name"), "last_name": r.get("last_name"),
                  "how_did_you_hear": r.get("how_did_you_hear")} for r in nocodb_all()]
    customers = [{"id": c["id"], "email": c["email"], "first_name": c["first_name"], "last_name": c["last_name"],
                  "billing": c.get("billing")} for c in shop_all("customers")]
    sources = {"sheets": vips, "forms": responses, "shop": customers}
    paths = []
    for tool, recs in sources.items():
        p = os.path.join(folder, f"{tool}.json")
        json.dump({"tool": tool, "records": recs}, open(p, "w"))
        paths.append(p)
    return sources, paths


def live_truth(folder):
    """The ground truth (generated ids) in the live tools' ids (ids.json), for scoring the links."""
    truth = json.load(open(os.path.join(DATA, "ground_truth.json")))
    ids = json.load(open(os.path.join(DATA, "ids.json")))
    people = {}
    for pid, recs in truth["people"].items():
        live = [{"tool": r["tool"], "id": ids[r["tool"]][str(r["id"])]} for r in recs
                if r["tool"] in ("sheets", "forms", "shop") and str(r["id"]) in ids.get(r["tool"], {})]
        if live:
            people[pid] = live
    path = os.path.join(folder, "truth.json")
    json.dump({"people": people, "traps": truth.get("traps", {})}, open(path, "w"))
    return path


def do_import():
    os.makedirs(STATE, exist_ok=True)
    folder = os.path.join(STATE, "import")
    os.makedirs(folder, exist_ok=True)
    sources, paths = export_sources(folder)
    out = os.path.join(folder, "links.json")
    r = subprocess.run([optum_binary(), "link", *paths, "-o", out, "--truth", live_truth(folder)], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"optum link: {r.stderr.strip()}")
    links = json.load(open(out))
    score = links.get("score", {})
    # Only records with an identity key move; each lands once (the service keys people by email).
    keyed = {(c["tool"], str(c["id"])) for cl in links.get("clusters", []) for c in cl.get("records", [])}
    unkeyed = [(t, str(rec["id"])) for t, recs in sources.items() for rec in recs if not rec.get("email")]
    body = {"responses": [{"legacy_id": rec["id"], **{k: rec.get(k) for k in ("email", "first_name", "last_name", "how_did_you_hear")}}
                          for rec in sources["forms"] if rec.get("email")],
            "vips": [{"legacy_row": rec["id"], **{k: rec.get(k) for k in ("email", "first_name", "last_name", "notes", "orders")}}
                     for rec in sources["sheets"] if rec.get("email")]}
    moved = http("POST", OWNED + "/admin/import", body)
    result = {"moved": moved, "sources": {t: len(v) for t, v in sources.items()}, "linked_records": len(keyed),
              "unkeyed": unkeyed, "precision": score.get("precision"), "recall": score.get("recall"),
              "false_links": len(score.get("false_links", []))}
    json.dump(result, open(os.path.join(STATE, "import.json"), "w"), indent=1)
    audit("import", **{k: v for k, v in result.items() if k != "unkeyed"})
    print(f"import: {moved}; link precision {score.get('precision')}, recall {score.get('recall')}, "
          f"{result['false_links']} false links, {len(unkeyed)} records without an identity key (left in the tools)")
    return result


# ---------------------------------------------------------------------------------------- checks

def system_of_record():
    return "owned" if (state().get("current") in ("switch", "retire")) else "tools"


def check_leads():
    leads = json.load(open(os.path.join(DATA, "live_leads.json"))) if os.path.exists(os.path.join(DATA, "live_leads.json")) else []
    if not leads:
        return True, "no sign-ups yet"
    owned = {norm(r["email"]) for r in http("GET", OWNED + "/forms/responses")}
    old = {norm(r.get("email")) for r in nocodb_all()} if state().get("current") != "retire" else set()
    problems, emails = [], sorted({x["email"] for x in leads})
    for e in emails:
        if e not in owned and e not in old:
            problems.append(f"{e}: sign-up not kept anywhere")
        n = len(crm_contacts(e))
        if n != 1:
            problems.append(f"{e}: {n} CRM contacts")
    return not problems, "; ".join(problems[:5]) or f"{len(leads)} sign-ups by {len(emails)} people: each kept, each one CRM contact"


def check_vips():
    counts = collections.Counter(norm(o["billing"]["email"]) for o in shop_all("orders", status="completed"))
    want = {e: n for e, n in counts.items() if n >= 5}
    if system_of_record() == "owned":
        have = {norm(v["email"]): (v["orders"], v["notes"]) for v in http("GET", OWNED + "/lists/vips")}
        where = "the owned service"
    else:
        have = {norm(r["fields"].get("email")): (count(r["fields"].get("orders")), r["fields"].get("notes")) for r in grist("VIPs/records")}
        where = "the spreadsheet"
    problems = []
    for e, n in want.items():
        if e not in have:
            problems.append(f"{e} missing")
        elif have[e][0] != n:
            problems.append(f"{e}: {have[e][0]} orders listed, {n} in the shop")
    notes_log = os.path.join(DATA, "live_notes.json")
    latest = {}
    for x in json.load(open(notes_log)) if os.path.exists(notes_log) else []:
        latest[x["email"]] = x["notes"]
    lost = [e for e, note in latest.items() if have.get(e, (None, None))[1] != note]
    if lost:
        problems.append(f"notes lost for {lost[:3]}")
    return not problems, "; ".join(problems[:5]) or f"{len(want)} VIPs as the shop says, {len(latest)} staff notes kept, in {where}"


def check_identity():
    path = os.path.join(STATE, "import.json")
    if not os.path.exists(path):
        return True, "nothing imported yet"
    r = json.load(open(path))
    ok = r.get("precision") is not None and r["precision"] >= 0.99 and r.get("false_links", 1) == 0
    return ok, f"link precision {r.get('precision')}, recall {r.get('recall')}, {r.get('false_links')} false links"


def crm_spec(*clients):
    with tempfile.TemporaryDirectory() as out:
        args = [optum_binary(), "infer", os.path.join(TESTCO, "recordings"), "--tool", "crm", "-q", "-o", out]
        for c in clients:
            args += ["--client", c]
        subprocess.run(args, check=True, capture_output=True)
        path = os.path.join(out, "crm.spec.json")
        return json.load(open(path))["operations"] if os.path.exists(path) else {}


def check_contract():
    new_ops = crm_spec("owned-lists")
    if not new_ops:
        return True, "the owned service hasn't called the CRM yet"
    old_ops = crm_spec("company")
    writes = {op for op in new_ops if not op.startswith("GET ")}
    extra = sorted(writes - set(old_ops))
    create = next((op for op in new_ops if op.startswith("POST ") and op.endswith("/Contact")), None)
    problems = []
    if extra:
        problems.append(f"writes the old glue never made: {extra}")
    if create:
        f_new = set(new_ops[create].get("request_fields", {}))
        f_old_all = set(old_ops.get(create, {}).get("request_fields", {}))
        if not f_new <= f_old_all:
            problems.append(f"contact fields the old glue never sent: {sorted(f_new - f_old_all)}")
    return not problems, "; ".join(problems) or "no write the old glue never made; contact fields within the old glue's"


def check(results_out=None):
    results = {"leads": check_leads(), "vips": check_vips(), "identity": check_identity(),
               "regulated": check_regulated(), "contract": check_contract()}
    for name, (ok, detail) in results.items():
        print(f"{'ok  ' if ok else 'FAIL'}  {name:9} {detail}")
    if results_out is not None:
        results_out.update({name: ("ok" if ok else "FAIL") + ": " + detail for name, (ok, detail) in results.items()})
    return all(ok for ok, _ in results.values())


# ------------------------------------------------------------------------------------- reconcile

def reconcile():
    """Each shadow sign-up against what the old glue did with it; the owned VIP list against the sheet's."""
    folder = os.path.join(STATE, "shadow")
    sheet_leads = {norm(r["fields"].get("email")) for r in grist("Leads/records")}
    agree, differ, waiting = 0, [], 0
    for f in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
        d = json.load(open(os.path.join(folder, f)))
        email = d["email"]
        if email not in sheet_leads:
            waiting += 1  # the leads glue hasn't run since
            continue
        contacts = crm_contacts(email)
        if len(contacts) != 1:
            differ.append({"submission": d["submission"], "email": email, "crm_contacts": len(contacts)})
            continue
        c = contacts[0]
        if d["crm"] == "would_create":
            want = d["contact"]
            got = {k: c.get(k) for k in ("firstName", "lastName", "emailAddress", "description")}
            got["emailAddress"] = norm(got["emailAddress"])
            if any((got.get(k) or None) != (want.get(k) or None) for k in got):
                differ.append({"submission": d["submission"], "owned": want, "old": got})
                continue
        agree += 1
    # Every row, hand-kept ones too (a blank order count is 0: rows staff added themselves).
    owned = {norm(v["email"]): (v["orders"] or 0, v["notes"] or None) for v in http("GET", OWNED + "/lists/vips")}
    sheet = {norm(r["fields"].get("email")): (count(r["fields"].get("orders")) or 0, r["fields"].get("notes") or None)
             for r in grist("VIPs/records") if r["fields"].get("email")}
    vip_diff = sorted(e for e in set(owned) | set(sheet) if owned.get(e) != sheet.get(e))
    print(f"reconcile: sign-ups {agree} agree, {len(differ)} differ, {waiting} not yet handled by the old glue; "
          f"VIP list {'agrees' if not vip_diff else f'differs for {len(vip_diff)}'} ({len(sheet)} VIPs)")
    for d in differ[:10]:
        print("  differ:", json.dumps(d)[:300])
    for e in vip_diff[:5]:
        print(f"  vip differs: {e}: owned {owned.get(e)}, sheet {sheet.get(e)}")
    return agree, differ, vip_diff


# ------------------------------------------------------------------------------------- a day

def day(a):
    """A business day: customers sign up and order, staff write notes; then the company's scheduled
    jobs (its sheets and forms scripts, while they're scheduled) and the owned service's VIP job."""
    c = ["docker", "compose", "-f", os.path.join(TESTCO, "compose.yaml")]
    subprocess.run(c + ["exec", "-T", "driver", "python", "/driver/business_day.py", "--orders", str(a.orders),
                        "--signups", str(a.signups), "--notes", str(a.notes), "--seed", str(a.seed)], check=True)
    if glue_scheduled():
        subprocess.run(c + ["exec", "-T", "company", "python", "leads_sync.py"], check=True)
        subprocess.run(c + ["exec", "-T", "company", "python", "vip_sheet.py"], check=True)
    if system_of_record() == "tools":
        http("POST", OWNED + "/admin/follow-notes", {})  # it follows the sheet every minute; now, for the checks
    print("owned VIP job:", http("POST", OWNED + "/jobs/vips", {}))


def resend_failed():
    """Sign-ups the website form saw fail (a non-2xx answer), sent again with the same submission id, as
    the form's own retry would: the service finishes each once (its claim makes a retry safe)."""
    path = os.path.join(DATA, "live_leads.json")
    leads = json.load(open(path)) if os.path.exists(path) else []
    stored = {r["submission_id"]: r for r in http("GET", OWNED + "/forms/responses")}
    done = 0
    for x in leads:
        if all(200 <= s < 300 for s in x.get("statuses", [])):
            continue
        r = stored.get(x["submission"])
        if not r:
            print(f"  {x['submission']}: not stored; can't resend without its answers")
            continue
        out = http("POST", OWNED + "/forms/signup", {"submission_id": x["submission"], **{k: r[k] for k in
                   ("email", "first_name", "last_name", "how_did_you_hear")}})
        x["statuses"] = x.get("statuses", []) + [200]
        x["resent"] = out
        done += 1
    json.dump(leads, open(path, "w"), indent=1)
    audit("resend_failed", resent=done)
    print(f"resent {done} failed sign-ups")


def measure():
    """Seconds from a sign-up to its person's CRM contact: the old glue (as scheduled here) against the
    owned service, from the recordings (forms / owned-lists, then crm)."""
    import statistics

    def at(s):
        return datetime.datetime.fromisoformat(s.replace("Z", "+00:00"))

    def lines(tool):
        p = os.path.join(TESTCO, "recordings", f"{tool}.jsonl")
        return [json.loads(x) for x in open(p)] if os.path.exists(p) else []
    created = collections.defaultdict(list)
    for r in lines("crm"):
        if r["method"] == "POST" and r["path"].endswith("/Contact") and r.get("client") in ("company", "owned-lists"):
            created[r["client"]].append(at(r["started"]))
    old_signups = [at(r["started"]) for r in lines("forms") if r["method"] == "POST" and "/public/shared-view/" in r["path"]]
    new_signups = [at(r["started"]) for r in lines("owned-lists") if r["method"] == "POST" and r["path"] == "/forms/signup"]

    def lag(signups, creates):
        out = []
        for s in signups:
            later = [c for c in creates if c >= s]
            if later:
                out.append((min(later) - s).total_seconds())
        return out
    for name, xs in (("old glue", lag(old_signups, created["company"])), ("owned service", lag(new_signups, created["owned-lists"]))):
        print(f"{name:13} " + (f"{len(xs)} sign-ups, median {statistics.median(xs):.2f} s, max {max(xs):.2f} s" if xs
                               else "nothing measured"))
    print("(the old glue runs hourly in the company; here it runs when a day is scripted, so its lag is the script's, "
          "an underestimate of the hourly schedule's)")


# ----------------------------------------------------------------------------------------- steps

def main():
    os.makedirs(STATE, exist_ok=True)
    if len(sys.argv) >= 2 and sys.argv[1] == "approve":
        ap = argparse.ArgumentParser(prog="stage2.py approve")
        ap.add_argument("step", choices=["switch", "retire"])
        ap.add_argument("--by", action="append", required=True)
        ap.add_argument("--valid-hours", type=float, default=24)
        a = ap.parse_args(sys.argv[2:])
        seen = {}
        print("The checks, as the approvers see them now:")
        check(seen)
        args = ["approve", AUDIT, "--stage", "stage2", "--step", a.step, "--checks", json.dumps(seen),
                "--valid-hours", str(a.valid_hours)]
        for b in a.by:
            args += ["--by", b]
        out = optum_audit(*args)
        if out.returncode:
            sys.exit(out.stderr.strip())
        print(f"approved: {a.step}, by {', '.join(sorted(set(a.by)))}, for {a.valid_hours:g} h")
        return
    if len(sys.argv) >= 2 and sys.argv[1] == "day":
        ap = argparse.ArgumentParser(prog="stage2.py day")
        ap.add_argument("--seed", type=int, default=1)
        ap.add_argument("--signups", type=int, default=8)
        ap.add_argument("--notes", type=int, default=3)
        ap.add_argument("--orders", type=int, default=4)
        day(ap.parse_args(sys.argv[2:]))
        return
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    step = sys.argv[1]
    if step == "import":
        do_import()
        record("import")
    elif step == "shadow":
        set_routes("shadow", [old_form_url(), OWNED_INTERNAL + "/forms/signup"], "sheets", glue=True)
        record("shadow")
        audit("shadow")
        print("shadow: the form posts to the forms tool and the owned service; the old tools and glue count")
    elif step == "reconcile":
        agree, differ, vip_diff = reconcile()
        record("reconcile", agree=agree, differ=len(differ), vip_differ=len(vip_diff))
        sys.exit(1 if differ or vip_diff or agree == 0 else 0)
    elif step == "switch":
        agree, differ, vip_diff = reconcile()
        if differ or vip_diff or agree < 5:
            sys.exit(f"not switching: needs 5+ agreeing sign-ups, none differing, the VIP list equal "
                     f"(have {agree}, {len(differ)} differing, {len(vip_diff)} VIPs differing)")
        if not check():
            sys.exit("not switching: a check fails before the switch")
        require_approval("switch")
        set_routes("live", [OWNED_INTERNAL + "/forms/signup"], OWNED_INTERNAL + "/lists/vips", glue=False)
        record("switch", agreed=agree)
        audit("switch", agreed=agree)
        print("switch: the owned service is live; the form posts to it, staff keep notes in it; "
              "the sheets and forms scripts are off; the old tools follow (written through)")
    elif step == "fallback":
        set_routes("shadow", [old_form_url(), OWNED_INTERNAL + "/forms/signup"], "sheets", glue=True)
        record("fallback")
        audit("fallback", note="no approval needed: getting back to safety never waits")
        print("fallback: the old tools and glue count again; the owned service is back to shadowing")
    elif step == "retire":
        if state().get("current") != "switch":
            sys.exit("not retiring: the stage must be switched (and its checks green) first")
        if not check():
            sys.exit("not retiring: a check fails")
        require_approval("retire")
        archive = os.path.join(STATE, "archive")
        os.makedirs(archive, exist_ok=True)
        t = tokens()["sheets"]
        req = urllib.request.Request(f"{SHEETS}/docs/{t['doc']}/download", headers={**HARNESS, "Authorization": "Bearer " + t["key"]})
        open(os.path.join(archive, "customer-lists.grist"), "wb").write(urllib.request.urlopen(req, timeout=300).read())
        json.dump({"VIPs": grist("VIPs/records"), "Leads": grist("Leads/records")}, open(os.path.join(archive, "sheets.json"), "w"))
        json.dump(nocodb_all(), open(os.path.join(archive, "form-responses.json"), "w"))
        open(os.path.join(STATE, "followers"), "w").write("off\n")  # nothing left to follow
        compose("stop", "sheets", "forms")
        record("retire", archived=sorted(os.listdir(archive)))
        audit("retire", archived=sorted(os.listdir(archive)))
        print("retire: the spreadsheet and form responses archived; the sheets and forms tools stopped, their scripts off")
    elif step == "check":
        sys.exit(0 if check() else 1)
    elif step == "resend-failed":
        resend_failed()
    elif step == "measure":
        measure()
    elif step == "audit":
        out = optum_audit("verify", AUDIT)
        print((out.stdout or out.stderr).strip())
        sys.exit(out.returncode)
    elif step == "status":
        print(json.dumps(state(), indent=1))
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
