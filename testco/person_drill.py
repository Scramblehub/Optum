#!/usr/bin/env python3
"""A personal data request, drilled end to end on the running test company with a throwaway person
(docs/person-requests.md): export everything about them, then erase it, keeping what the law says to
keep, and check the systems afterwards.

    python3 testco/person_drill.py            # writes testco/data/person/<run>/: plan, export, checks
    python3 testco/person_drill.py --person RUN   # the same person again (an erasure that stopped half way)

1. A throwaway person, made the way the company makes customers: a shop account and an order that's
   paid (the generated services invoice it, making their partner in accounting), and a sign-up through
   the website form (the lists service keeps the response and the lead, and makes their CRM contact).
   Also a throwaway "family member": a CRM contact with their own email and the person's phone.
2. Every system exported (shop customers and orders, CRM contacts, accounting partners and invoices,
   the lists service's responses, leads and VIPs) and `optum person` run with the company's rules
   (testco/person_rules.json). The family member's contact comes back as "ask": it shares only a phone.
   The drill decides it isn't theirs (--not-theirs), as the person handling the request would, and
   plans again.
3. Two approvals of the plan (the test bench's approver, in its own log), then each system's adapter
   carries out its records: delete, or anonymise (the order's billing details; the partner's contact
   details and name), never the invoice (tax law). The lists service erases its own in one
   transaction (POST /person/erase).
4. Every system exported again and `optum person --verify`: everything to delete gone, everything
   anonymised emptied, the invoice still there, nothing else holding the person's email or phone.
5. What erasure can't reach, measured and reported, not hidden: audit logs and recordings that hold
   the email. The family member's contact is removed after (it's the drill's own throwaway record).

Requests carry the harness header, so they aren't learnt as the company's traffic; the services'
own calls (the lists service making the CRM contact) are recorded as usual.
"""
import getpass
import json
import os
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from load import HARNESS, Odoo, crm_api, shop_api  # noqa: E402
sys.path.insert(0, os.path.join(HERE, "stages"))
from stage1 import optum_binary  # noqa: E402

LISTS = "http://127.0.0.1:7200"
RULES = os.path.join(HERE, "person_rules.json")
STATE = os.path.join(HERE, "data", "person")
AUDIT, BENCH = os.path.join(STATE, "audit.jsonl"), os.path.join(STATE, "bench-audit.jsonl")
COMPOSE = ["docker", "compose", "-f", os.path.join(HERE, "compose.yaml")]
PLATFORM_DBS = ["owned", "lists", "gen_orders", "gen_webhook", "gen_lifecycle"]  # every service on the platform
KEYS = ["shop.orders.customer_id=shop.customers", "accounting.invoices.partner_id=accounting.partners",
        "lists.leads.crm_contact=crm.contacts", "lists.leads.submission=lists.responses"]


def optum(*args):
    return subprocess.run([optum_binary(), *args], capture_output=True, text=True)


def audit(action, **detail):
    out = optum("audit", "append", AUDIT, "--actor", f"person-drill ({getpass.getuser()})", "--action", action,
                "--subject", "person request", "--detail", json.dumps(detail))
    if out.returncode:
        sys.exit(f"audit log: {out.stderr.strip()}")


def lists(method, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(LISTS + path, data, {"Content-Type": "application/json", **HARNESS}, method=method)
    with urllib.request.urlopen(req, timeout=120) as r:
        return json.loads(r.read())


def paged_shop(path):
    out, page = [], 1
    while True:
        batch = shop_api("GET", f"{path}{'&' if '?' in path else '?'}per_page=100&page={page}")
        if not batch:
            return out
        out += batch
        page += 1


# ------------------------------------------------------------------------------- 1. the person

def make_person(run):
    email, phone = f"erin.drill.{run}@drill.example.org", f"+44 7700 9{run % 100000:05d}"
    family = f"fam.drill.{run}@drill.example.org"
    billing = {"first_name": "Erin", "last_name": "Drill", "email": email, "phone": phone, "address_1": "1 Drill Lane",
               "city": "Testford", "postcode": "TE1 1ST", "country": "GB"}
    customer = shop_api("POST", "/customers", {"email": email, "first_name": "Erin", "last_name": "Drill",
                                               "username": f"erin.drill.{run}", "billing": billing})
    product = shop_api("GET", "/products?per_page=1")[0]
    order = shop_api("POST", "/orders", {"customer_id": customer["id"], "status": "pending", "currency": "GBP",
                                         "billing": billing, "line_items": [{"product_id": product["id"], "quantity": 1}]})
    charge = f"ch_person_drill_{run}"
    event = json.dumps({"type": "charge.succeeded", "data": {"object": {
        "id": charge, "amount": round(float(order["total"]) * 100), "metadata": {"order_id": str(order["id"])}}}}).encode()
    ports = {"owned": 7000, "generated-orders": 7101, "generated-webhook": 7102, "generated-lifecycle": 7103}
    for url in open(os.path.join(HERE, "data", "stripe_endpoints")).read().split():  # where Stripe sends events now
        target = f"http://127.0.0.1:{ports[url.split('//')[1].split('.')[0]]}/stripe-events"
        try:
            urllib.request.urlopen(urllib.request.Request(target, event, {"Content-Type": "application/json", **HARNESS}), timeout=120)
        except urllib.error.HTTPError:
            pass
    signup = lists("POST", "/forms/signup", {"submission_id": f"person-drill-{run}", "email": email, "first_name": "Erin",
                                              "last_name": "Drill", "how_did_you_hear": "drill"})
    fam = crm_api("POST", "/Contact", {"firstName": "Fam", "lastName": "Drill", "emailAddress": family, "phoneNumber": phone})
    for _ in range(30):  # the invoice: made by the generated services from the payment event
        inv = Odoo()("account.move", "search_read", [["ref", "=", f"order {order['id']}"], ["move_type", "=", "out_invoice"]],
                     fields=["id", "state"])
        if inv:
            break
        time.sleep(2)
    return {"run": run, "email": email, "phone": phone, "customer": customer["id"], "order": order["id"], "invoice": inv[0]["id"] if inv else None,
            "signup": signup, "family_contact": fam["id"]}


# ------------------------------------------------------------------------------- 2. the exports

def export_all(folder):
    """Every system's records, as optum person reads them: one file per source."""
    os.makedirs(folder, exist_ok=True)
    odoo = Odoo()
    sources = {
        "shop.customers": [{"id": c["id"], "email": c["email"], "first_name": c["first_name"], "last_name": c["last_name"],
                            "billing": c["billing"], "shipping": c["shipping"]} for c in paged_shop("/customers")],
        "shop.orders": [{"id": o["id"], "customer_id": o["customer_id"] or None, "status": o["status"], "total": o["total"],
                         "billing": o["billing"], "shipping": o["shipping"]} for o in paged_shop("/orders?status=any")],
        "crm.contacts": [],
        "accounting.partners": odoo("res.partner", "search_read", [], fields=["id", "name", "email", "phone", "street", "city", "zip"]),
        "accounting.invoices": [{**m, "partner_id": m["partner_id"][0] if m["partner_id"] else None}
                                for m in odoo("account.move", "search_read", [["move_type", "=", "out_invoice"]],
                                              fields=["id", "name", "ref", "partner_id", "amount_total", "state"])],
        "lists.responses": [{"id": r["submission_id"], **r} for r in lists("GET", "/forms/responses")],
        "lists.leads": [{"id": r["email"], **r} for r in lists("GET", "/lists/leads")],
        "lists.vips": [{"id": r["email"], **r} for r in lists("GET", "/lists/vips")],
    }
    offset = 0
    while True:
        page = crm_api("GET", f"/Contact?select=emailAddress,phoneNumber,firstName,lastName&maxSize=200&offset={offset}")
        sources["crm.contacts"] += [{"id": c["id"], "emailAddress": c.get("emailAddress"), "phoneNumber": c.get("phoneNumber"),
                                     "firstName": c.get("firstName"), "lastName": c.get("lastName")} for c in page["list"]]
        offset += 200
        if offset >= page["total"]:
            break
    paths = []
    for tool, records in sources.items():
        path = os.path.join(folder, f"{tool}.json")
        json.dump({"tool": tool, "records": records}, open(path, "w"))
        paths.append(path)
    return paths


def person_args(person, paths):
    args = ["person", "--email", person["email"], "--phone", person["phone"], "--phone-country", "44"]
    for p in paths:
        args += ["--source", p]
    for k in KEYS:
        args += ["--key", k]
    return args


# ------------------------------------------------------------------------------- 3. the erasure

def gone_ok(call):
    """A delete of something already gone is done: the erasure can be run again after stopping."""
    try:
        call()
        return "done"
    except urllib.error.HTTPError as e:
        if e.code == 404:
            return "already gone"
        raise


def carry_out(plan, ids):
    """Each system's adapter: the plan's records for that system, by their action. Every action is
    safe to repeat, so an erasure that stopped half way is finished by running the plan again."""
    odoo, done = Odoo(), []
    erase_lists = []
    for r in plan["records"]:
        tool, rid, action = r["tool"], ids.get(r["id"], r["id"]), r["action"]  # the plan's tokens, back to ids
        if action in ("keep", "ask"):
            continue
        if tool.startswith("lists."):
            erase_lists.append({"kind": tool.split(".", 1)[1], "id": rid})
            continue
        result = "done"
        if tool == "shop.customers" and action == "delete":
            result = gone_ok(lambda: shop_api("DELETE", f"/customers/{rid}?force=true"))
        elif tool == "shop.orders" and action == "anonymise":
            change = {}
            for f, v in [(f, "") for f in r["fields"]] + list(r.get("set", {}).items()):
                obj, key = f.split(".", 1)
                change.setdefault(obj, {})[key] = v
            shop_api("PUT", f"/orders/{rid}", change)
        elif tool == "crm.contacts" and action == "delete":
            result = gone_ok(lambda: crm_api("DELETE", f"/Contact/{rid}"))
        elif tool == "accounting.partners" and action == "anonymise":
            odoo("res.partner", "write", [rid], {**{f: False for f in r["fields"]}, **r.get("set", {})})
        else:
            raise SystemExit(f"no adapter for {action} on {tool}: stopping (run the plan again once there is one)")
        done.append({"tool": tool, "id": rid, "action": action, "result": result})
    if erase_lists:
        out = lists("POST", "/person/erase", {"plan_id": plan["plan_id"], "records": erase_lists})
        done.append({"tool": "lists", "erased": out["erased"]})
    return done


def forget_everywhere(person, plan):
    """Every platform service forgets the person: their audit entries carry a reference, never the
    email, and the reference stops resolving. Identities go on stdin, never in a command line."""
    out = {}
    for db in PLATFORM_DBS:
        r = subprocess.run([*COMPOSE, "exec", "-T", "owned", "python", "-m", "optum_platform", "forget",
                            "--dsn", f"postgresql://owned:ownedTestPassword00@owned-db:5432/{db}", "--plan", plan["plan_id"],
                            "--actor", f"person-drill ({getpass.getuser()})"],
                           input=person["email"] + "\n", capture_output=True, text=True)
        if r.returncode:
            raise SystemExit(f"forget in {db}: {r.stderr.strip()[-300:]}")
        out[db] = json.loads(r.stdout.strip().splitlines()[-1])["forgotten"]
    return out


def psql(db, sql):
    r = subprocess.run([*COMPOSE, "exec", "-T", "owned-db", "psql", "-U", "owned", "-d", db, "-At", "-c", sql],
                       capture_output=True, text=True)
    return r.stdout.strip() if r.returncode == 0 else None


# ------------------------------------------------------------------------------- 5. what's left

def left_behind(person):
    """Places erasure doesn't reach: audit logs (hash-chained, so never rewritten) and recordings."""
    email = person["email"]
    found = {}
    path = os.path.join(HERE, "data", "stage2", "audit.jsonl")
    found["lists service's audit file: the email"] = sum(email in line for line in open(path)) if os.path.exists(path) else 0
    for db in PLATFORM_DBS:
        n = psql(db, f"select count(*) from platform_audit where (detail::text || subject) like '%{email}%'")
        known = psql(db, f"select count(*) from platform_people where identity = '{email}'")
        found[f"{db}: audit entries with the email"] = int(n) if n else n
        found[f"{db}: still resolvable"] = int(known) if known else known
    # The recorder pseudonymises emails; a username made from their name isn't recognised as personal.
    username = email.split("@")[0]
    rec, user = 0, 0
    for f in os.listdir(os.path.join(HERE, "recordings")):
        if f.endswith(".jsonl"):
            for line in open(os.path.join(HERE, "recordings", f)):
                rec += email in line
                user += f'"username": "{username}"' in line
    found["recordings: the email in clear"] = rec
    run_dir = os.path.join(STATE, str(person.get("run", "")))
    found["this run's own files: the email"] = sum(
        email in open(os.path.join(dp, f), errors="replace").read() for dp, _, fs in os.walk(run_dir) for f in fs)
    found["recordings: a username made from their name, in clear"] = user
    return found


def main():
    resume = sys.argv[sys.argv.index("--person") + 1] if "--person" in sys.argv else None
    run = int(resume) if resume else int(time.time())
    folder = os.path.join(STATE, str(run))
    os.makedirs(folder, exist_ok=True)
    if resume:  # the same throwaway person: a fresh export, a fresh plan, a fresh approval
        person = json.load(open(os.path.join(folder, "person.json")))
        print(f"1. the throwaway person of run {run}, again")
    else:
        print("1. a throwaway person and a throwaway family member")
        person = make_person(run)
        json.dump(person, open(os.path.join(folder, "person.json"), "w"), indent=1)
        audit("drill_person_made", run=run, order=person["order"], invoice=person["invoice"])
        print(f"   order {person['order']}, invoice {person['invoice']}, sign-up {person['signup'].get('submission')}, "
              f"family contact {person['family_contact']}")

    plan_path, ids_path = os.path.join(folder, "plan.json"), os.path.join(folder, "ids.json")
    work = tempfile.TemporaryDirectory()  # the systems' exports and the person's: never kept after the run
    export_path = os.path.join(work.name, "export.json")
    if resume and os.path.exists(plan_path):
        # Finish the plan that was approved, never a new one: after a partial erasure a new plan can miss
        # records whose identity is already gone but whose other details aren't. Every action is safe
        # to repeat. Anything new holding the identity still shows in the check.
        plan = json.load(open(plan_path))
        print(f"2. the approved plan {plan['plan_id']}, finished")
        audit("resumed", plan_id=plan["plan_id"])
        done = carry_out(plan, json.load(open(ids_path))["ids"] if os.path.exists(ids_path) else {})
        forgotten = forget_everywhere(person, plan)
        audit("erased", plan_id=plan["plan_id"], done=done, forgotten=forgotten)
        return check_and_report(person, folder, plan, plan_path, work)
    print("2. export and plan")
    paths = export_all(os.path.join(work.name, "before"))
    first = optum(*person_args(person, paths), "--rules", RULES, "-f", "json", "--ids", os.path.join(work.name, "ids-first.json"))
    if first.returncode:
        sys.exit(f"optum person: {first.stderr.strip()}")
    asked = [r for r in json.loads(first.stdout)["records"] if r["action"] == "ask"]
    print(f"   asked: {[(r['tool'], r['id']) for r in asked]}")
    decide = []
    for r in asked:  # the drill knows which is the family member: it made it
        if r["tool"] == "crm.contacts" and r["id"] == person["family_contact"]:
            decide += ["--not-theirs", f"crm.contacts:{r['id']}"]
    out = optum(*person_args(person, paths), "--rules", RULES, *decide, "-f", "json", "-o", plan_path, "--export", export_path,
                "--ids", ids_path)
    if out.returncode:
        sys.exit(f"optum person: {out.stderr.strip()}")
    optum(*person_args(person, paths), "--rules", RULES, *decide, "-o", os.path.join(folder, "plan.md"),
          "--ids", os.path.join(work.name, "ids-md.json"))
    plan = json.load(open(plan_path))
    exported = json.load(open(export_path))
    audit("export_delivered", plan_id=plan["plan_id"], records=len(exported["records"]))  # to the person; not kept here
    print(f"   plan {plan['plan_id']}: {plan['summary']['by_action']}; export: {len(exported['records'])} records (delivered, not kept)")
    if plan["warnings"]:
        sys.exit("   the plan has warnings, stopping: " + "; ".join(plan["warnings"]))
    if plan["summary"]["by_action"].get("ask"):
        sys.exit("   records still to decide, stopping")

    print("3. two approvals, then the erasure")
    step = f"erase {plan['plan_id']}"
    if not os.path.exists(BENCH):
        optum("audit", "init-test-bench", BENCH)
    optum("audit", "approve-test", BENCH, "--stage", "person request", "--step", step,
          "--reason", "test company: a throwaway person, the plan as shown: " + json.dumps(plan["summary"]))
    use = optum("audit", "use-approval", BENCH, "--stage", "person request", "--step", step, "--approvers", "2",
                "--actor", f"person-drill ({getpass.getuser()})", "--test-bench")
    audit("test_bench_approval", step=step, ok=use.returncode == 0)
    if use.returncode:
        sys.exit(f"   not approved: {(use.stderr or use.stdout).strip()}")
    done = carry_out(plan, json.load(open(ids_path))["ids"] if os.path.exists(ids_path) else {})
    forgotten = forget_everywhere(person, plan)
    audit("erased", plan_id=plan["plan_id"], done=done, forgotten=forgotten)
    by_erase = sum(d.get("erased", {}).get("people_forgotten", 0) for d in done)
    print(f"   done: {len(done)} actions; the person forgotten by {by_erase + sum(forgotten.values())} platform service(s) "
          f"that knew them (the others never held their email)")
    return check_and_report(person, folder, plan, plan_path, work)


def check_and_report(person, folder, plan, plan_path, work):
    print("4. check")
    after = export_all(os.path.join(work.name, "after"))
    ids_path = os.path.join(folder, "ids.json")
    ids = ["--ids", ids_path] if os.path.exists(ids_path) else []
    check = optum(*person_args(person, after), "--rules", RULES, "--verify", plan_path, *ids, "-f", "json", "-o", os.path.join(folder, "check.json"))
    optum(*person_args(person, after), "--rules", RULES, "--verify", plan_path, *ids, "-o", os.path.join(folder, "check.md"))
    result = json.load(open(os.path.join(folder, "check.json")))
    audit("verified", plan_id=plan["plan_id"], ok=result["ok"], failed=result["failed"])
    print(f"   {'ok' if result['ok'] else 'NOT OK'}: {result['failed']} failed, {result['undecided']} undecided")

    if result["ok"]:  # done and checked: nothing here names the person any more
        if os.path.exists(ids_path):
            os.remove(ids_path)
        json.dump({"run": person.get("run", os.path.basename(folder)), "erased": True}, open(os.path.join(folder, "person.json"), "w"))

    print("5. what erasure doesn't reach")
    left = left_behind(person)
    json.dump(left, open(os.path.join(folder, "left_behind.json"), "w"), indent=1)
    for where, n in left.items():
        print(f"   {where}: {n}")
    gone_ok(lambda: crm_api("DELETE", f"/Contact/{person['family_contact']}"))  # the drill's own throwaway
    audit("drill_cleanup", family_contact=person["family_contact"])
    work.cleanup()

    print(f"results: {folder} (the plan, the check, what's left; no one's data)")
    sys.exit(0 if result["ok"] and check.returncode == 0 else 1)


if __name__ == "__main__":
    main()
