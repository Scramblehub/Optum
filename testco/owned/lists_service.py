#!/usr/bin/env python3
"""The owned lists service: replaces the spreadsheet and the forms tool in stage 2
(docs/plans/phase3.md), with the glue around them. Written by hand from the learned specs (the
forms tool's responses, the spreadsheet's VIPs and Leads tabs, the CRM contact the leads glue makes),
on the platform's rules: every write in a transaction, idempotent sign-ups, an append-only audit.

Old (two rented tools and two scripts):
  website form -> forms tool (NocoDB) --leads_sync.py, hourly--> CRM contact + a Leads row (Grist)
  shop orders --vip_sheet.py, weekly--> VIPs tab (Grist), where staff keep notes
New (one service):
  website form -> POST /forms/signup -> the response kept, the person's CRM contact found or made, one lead
  shop orders -> the VIP list (recomputed every 10 minutes), staff notes kept with it

One owner per step (docs/plans/phase3.md, "the two-way sync"):
  MODE=shadow  the old tools count. Sign-ups arrive here too (the form posts to both) and are kept, but
               the CRM is only read: what it would do goes to /data/stage2/shadow/. Staff notes are
               written in the spreadsheet; this service follows them (pulled every minute).
  MODE=live    this service counts: it makes the CRM contacts and holds the notes. The old tools follow,
               for the fallback: each response is written through to the forms tool, each note and
               VIP to the spreadsheet, so switching back loses nothing.
The mode file /data/stage2/mode (written by stages/stage2.py) wins over the environment.
"""
import collections
import datetime
import hashlib
import http.server
import json
import os
import re
import sys
import threading
import time
import urllib.parse

import requests

sys.path.insert(0, "/platform")
from optum_platform import Platform  # noqa: E402

# --- configuration: from the environment (the URLs default to the tools' internal names; secrets
# only from the environment, never in code, so the service can be handed over as it is)
def _secret(name):
    value = os.environ.get(name)
    if not value:
        raise SystemExit(f"{name} isn't set: secrets come from the environment")
    return value


SHOP = os.environ.get("SHOP_URL", "http://shop.testco.internal:8080/wp-json/wc/v3")
SHOP_AUTH = (os.environ.get("SHOP_USER", "admin"), _secret("SHOP_PASSWORD"))
CRM = os.environ.get("CRM_URL", "http://crm.testco.internal:8090/api/v1")
CRM_AUTH = (os.environ.get("CRM_USER", "admin"), _secret("CRM_PASSWORD"))
SHEETS = os.environ.get("SHEETS_URL", "http://sheets.testco.internal:8484/api")  # retired: the fallback's write-through only
FORMS = os.environ.get("FORMS_URL", "http://forms.testco.internal:8086/api/v2")


def tool_tokens():
    """The retired tools' API keys (for the fallback's write-through), kept where the company keeps secrets."""
    return json.load(open(os.environ.get("TOOL_TOKENS", "/data/tool_tokens.json")))

STATE = "/data/stage2"
ACTOR = "lists-service"
PORT = int(os.environ.get("PORT", "7200"))
PLATFORM = Platform(os.environ["SERVICE_DSN"], service="lists", migrations="/owned/lists_migrations")
PLATFORM.migrate()
os.makedirs(os.path.join(STATE, "shadow"), exist_ok=True)
VIP_MIN_ORDERS = 5
EMAIL_IN_TEXT = re.compile(r"[A-Za-z0-9._%+'-]+@[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)+")  # the VIP rule the company uses (vip_report.py)


def mode():
    try:
        return open(os.path.join(STATE, "mode")).read().strip()
    except OSError:
        return os.environ.get("MODE", "shadow")


def followers():
    """Whether the old tools still follow (live, before they're retired): /data/stage2/followers."""
    try:
        return open(os.path.join(STATE, "followers")).read().strip() != "off"
    except OSError:
        return True


def audit(event, **fields):
    """The service's own log: as the platform's audit, never an email: the person's reference, which
    an erasure makes meaningless."""
    fields = {k: (EMAIL_IN_TEXT.sub(lambda m: PLATFORM.person(m.group(0)), v) if isinstance(v, str) else v)
              for k, v in fields.items()}
    line = {"at": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="milliseconds"),
            "event": event, "mode": mode(), **fields}
    with open(os.path.join(STATE, "audit.jsonl"), "a") as f:
        f.write(json.dumps(line) + "\n")


def norm_email(email):
    """An email as one person's key: trimmed and lower-cased; nothing else (dots and plus tags are
    different addresses at most providers)."""
    email = (email or "").strip().lower()
    return email if email.count("@") == 1 and "." in email.split("@")[1] and email.split("@")[0] else None


# ------------------------------------------------------------------------- the tools it talks to

def crm_contact(email):
    found = requests.get(CRM + "/Contact", params={"maxSize": 1, "select": "id", "where[0][type]": "equals",
                                                    "where[0][attribute]": "emailAddress", "where[0][value]": email},
                         auth=CRM_AUTH, timeout=60).json()
    return found["list"][0]["id"] if found.get("total") else None


def contact_fields(email, answers):
    # The same contact the leads glue makes, field for field (the contract check compares them).
    return {"firstName": answers.get("first_name"), "lastName": answers.get("last_name"), "emailAddress": email,
            "description": f"Signed up through the website form (heard via {answers.get('how_did_you_hear') or 'unknown'})"}


def crm_create(fields):
    r = requests.post(CRM + "/Contact", json=fields, auth=CRM_AUTH, headers={"X-Skip-Duplicate-Check": "true"}, timeout=60)
    r.raise_for_status()
    return r.json()["id"]


def sheet(path):
    t = tool_tokens()["sheets"]
    return f"{SHEETS}/docs/{t['doc']}/tables/{path}", {"Authorization": "Bearer " + t["key"]}


def forms_write_through(answers):
    """Live: the response also goes to the forms tool, so a fallback finds every response there."""
    t = tool_tokens()["forms"]
    requests.post(f"{FORMS}/tables/{t['table']}/records", headers={"xc-token": t["token"]}, timeout=60, json=[
        {k: answers.get(k) for k in ("first_name", "last_name", "email", "how_did_you_hear")}]).raise_for_status()


def sheet_write_through(rows):
    url, auth = sheet("VIPs/records")
    for i in range(0, len(rows), 100):
        requests.put(url, json={"records": rows[i:i + 100]}, headers=auth, timeout=60).raise_for_status()


# ------------------------------------------------------------------------------------ sign-ups

def handle_signup(answers):
    email = norm_email(answers.get("email"))
    if not email:
        return 400, {"error": "an email address is needed"}
    sub = str(answers.get("submission_id") or "")
    if not sub:  # no id from the form: the same answers within the same minute count once
        minute = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M")
        sub = "h:" + hashlib.sha256(json.dumps([email, answers.get("how_did_you_hear"), minute]).encode()).hexdigest()[:16]
    claim = PLATFORM.claim(f"signup {sub}", ACTOR)
    if claim.done:
        audit("duplicate_signup", submission=sub)
        return 200, claim.result
    if claim.busy:
        return 409, {"retry": True}
    try:
        with PLATFORM.transaction(ACTOR) as tx:
            tx.execute("insert into responses (submission_id, email, first_name, last_name, how_did_you_hear, origin) "
                       "values (%s, %s, %s, %s, %s, 'form') on conflict do nothing",
                       (sub, email, answers.get("first_name"), answers.get("last_name"), answers.get("how_did_you_hear")))
            tx.audit("response_received", sub, after={"email": email}, table="responses", key={"submission_id": sub})
        existing = crm_contact(email)
        fields = contact_fields(email, answers)
        if mode() == "live":
            contact = existing or crm_create(fields)
            with PLATFORM.transaction(ACTOR) as tx:
                made = tx.execute("insert into leads (email, first_name, last_name, source, submission, crm_contact) "
                                  "values (%s, %s, %s, %s, %s, %s) on conflict (email) do nothing returning email",
                                  (email, answers.get("first_name"), answers.get("last_name"),
                                   answers.get("how_did_you_hear"), sub, contact)).fetchone()
                if made:
                    tx.audit("lead_created", email, after={"crm_contact": contact}, table="leads", key={"email": email})
            if followers():
                forms_write_through({**answers, "email": email})
            result = {"submission": sub, "crm_contact": contact, "created": existing is None}
            audit("contact_created" if existing is None else "contact_found", submission=sub, email=email, contact=contact)
        else:
            result = {"submission": sub, "crm": "exists" if existing else "would_create",
                      "contact": None if existing else fields, "crm_contact": existing}
            json.dump({**result, "email": email, "at": time.time()},
                      open(os.path.join(STATE, "shadow", f"{sub.replace('/', '_')}.json"), "w"))
            audit("shadow_signup", submission=sub, email=email, crm=result["crm"])
        claim.finish(result)
        return 200, result
    except Exception as e:  # noqa: BLE001
        claim.release(f"{type(e).__name__}: {e}")
        audit("error", submission=sub, error=f"{type(e).__name__}: {e}")
        return 500, {"error": "not handled; please retry"}


# ----------------------------------------------------------------------------------------- VIPs

def compute_vips():
    """Customers with VIP_MIN_ORDERS or more completed orders, from the shop; notes are kept."""
    counts, names = collections.Counter(), {}
    page = 1
    while True:
        batch = requests.get(SHOP + "/orders", params={"per_page": 100, "page": page, "status": "completed"},
                             auth=SHOP_AUTH, timeout=120).json()
        if not batch:
            break
        for o in batch:
            email = norm_email(o["billing"]["email"])
            if email:
                counts[email] += 1
                names[email] = (o["billing"]["first_name"], o["billing"]["last_name"])
        page += 1
    vips = {e: n for e, n in counts.items() if n >= VIP_MIN_ORDERS}
    changed = []
    with PLATFORM.transaction(ACTOR) as tx:
        have = dict(tx.execute("select email, orders from vips").fetchall())
        for email, n in vips.items():
            if have.get(email) != n:
                tx.execute("insert into vips (email, first_name, last_name, orders) values (%s, %s, %s, %s) "
                           "on conflict (email) do update set orders = excluded.orders, first_name = excluded.first_name, "
                           "last_name = excluded.last_name, updated_at = now()", (email, *names[email], n))
                changed.append(email)
        tx.audit("vips_computed", "vips", after={"vips": len(vips), "changed": len(changed)})
    if mode() == "live" and changed and followers():
        sheet_write_through([{"require": {"email": e}, "fields": {"first_name": names[e][0], "last_name": names[e][1],
                                                                  "orders": vips[e]}} for e in changed])
    return len(vips), len(changed)


def patch_note(email, notes):
    if mode() != "live":
        return 409, {"error": "the spreadsheet holds the notes until the switch; write them there"}
    with PLATFORM.transaction(ACTOR) as tx:
        row = tx.execute("select notes from vips where email = %s for update", (email,)).fetchone()
        if not row:
            return 404, {"error": "no such VIP"}
        tx.execute("update vips set notes = %s, updated_at = now() where email = %s", (notes, email))
        tx.audit("note_written", email, before={"notes": row[0]}, after={"notes": notes}, table="vips", key={"email": email})
    if followers():
        sheet_write_through([{"require": {"email": email}, "fields": {"notes": notes}}])
    audit("note_written", email=email)
    return 200, {"email": email, "notes": notes}


def follow_notes():
    """Shadow: the spreadsheet holds the notes; this service follows them."""
    url, auth = sheet("VIPs/records")
    rows = requests.get(url, headers=auth, timeout=60).json()["records"]
    n = 0
    with PLATFORM.transaction(ACTOR) as tx:
        have = dict(tx.execute("select email, notes from vips").fetchall())
        for r in rows:
            email, notes = norm_email(r["fields"].get("email")), r["fields"].get("notes")
            if email and email in have and (have[email] or None) != (notes or None):
                tx.execute("update vips set notes = %s, updated_at = now() where email = %s", (notes, email))
                tx.audit("note_followed", email, before={"notes": have[email]}, after={"notes": notes},
                         table="vips", key={"email": email})
                n += 1
    return n


def background():
    last_vips = 0
    while True:
        try:
            if mode() != "live":
                follow_notes()
            if time.time() - last_vips > 600:
                compute_vips()
                last_vips = time.time()
        except Exception as e:  # noqa: BLE001 (keep running; the audit log keeps the reason)
            audit("error", job="background", error=f"{type(e).__name__}: {e}")
        time.sleep(60)


# --------------------------------------------------------------------------------------- import

def import_records(body):
    """The tools' existing records, moved in once, by identity (the harness links them first with
    `optum link` and sends only records it could key by email). Re-running adds nothing twice."""
    n_resp = n_vip = n_lead = 0
    with PLATFORM.transaction(ACTOR) as tx:
        for r in body.get("responses", []):
            email = norm_email(r.get("email"))
            if not email:
                continue
            sub = f"legacy:{r['legacy_id']}"
            got = tx.execute("insert into responses (submission_id, email, first_name, last_name, how_did_you_hear, origin, "
                             "legacy_id) values (%s, %s, %s, %s, %s, 'imported', %s) on conflict do nothing returning 1",
                             (sub, email, r.get("first_name"), r.get("last_name"), r.get("how_did_you_hear"),
                              str(r["legacy_id"]))).fetchone()
            n_resp += bool(got)
            got = tx.execute("insert into leads (email, first_name, last_name, source, submission) values (%s, %s, %s, %s, %s) "
                             "on conflict (email) do nothing returning 1",
                             (email, r.get("first_name"), r.get("last_name"), r.get("how_did_you_hear"), sub)).fetchone()
            n_lead += bool(got)
        for v in body.get("vips", []):
            email = norm_email(v.get("email"))
            if not email:
                continue
            got = tx.execute("insert into vips (email, first_name, last_name, orders, notes, legacy_row) "
                             "values (%s, %s, %s, %s, %s, %s) on conflict (email) do update set notes = excluded.notes, "
                             "legacy_row = excluded.legacy_row where vips.legacy_row is null returning 1",
                             (email, v.get("first_name"), v.get("last_name"), v.get("orders") or 0, v.get("notes"),
                              str(v["legacy_row"]))).fetchone()
            n_vip += bool(got)
        tx.audit("imported", "lists", after={"responses": n_resp, "leads": n_lead, "vips": n_vip})
    audit("imported", responses=n_resp, leads=n_lead, vips=n_vip)
    return {"responses": n_resp, "leads": n_lead, "vips": n_vip}


# ------------------------------------------------------------------- personal data requests

ERASE_ORDER = (("leads", "email"), ("responses", "submission_id"), ("vips", "email"))  # leads point at responses


def erase(body):
    """Carry out the records of an approved erasure plan (optum person) that this service holds, in
    one transaction: {"plan_id", "records": [{"kind": "leads"|"responses"|"vips", "id"}]}. The audit
    names the plan and the counts, never the person. The approval is checked by whoever calls this
    (the platform's request harness), not here."""
    plan_id = str(body.get("plan_id") or "")
    if not plan_id:
        return 400, {"error": "plan_id is needed: an erasure runs only from an approved plan"}
    by_kind = collections.defaultdict(list)
    for r in body.get("records") or []:
        if r.get("kind") not in dict(ERASE_ORDER):
            return 400, {"error": f"unknown kind: {r.get('kind')}"}
        by_kind[r["kind"]].append(str(r["id"]))
    counts = {}
    with PLATFORM.transaction(ACTOR) as tx:
        # Who they are, before their rows go: each is forgotten too, so the audit's references to
        # them stop resolving (the hash-chained audit itself is never rewritten).
        people = set(by_kind.get("leads", []) + by_kind.get("vips", []))
        if by_kind.get("responses"):
            people |= {r[0] for r in tx.execute("select email from responses where submission_id = any(%s)", (by_kind["responses"],))}
        for kind, key in ERASE_ORDER:
            ids = by_kind.get(kind, [])
            if kind == "responses" and ids:  # a lead made from one of them goes with it
                tx.execute("delete from leads where submission = any(%s)", (ids,))
            counts[kind] = tx.execute(f"delete from {kind} where {key} = any(%s) returning {key}", (ids,)).rowcount if ids else 0
        counts["people_forgotten"] = sum(tx.forget(p) for p in people)
        tx.audit("person_erased", f"plan {plan_id}", after=counts)
    audit("person_erased", plan_id=plan_id, **counts)
    return 200, {"plan_id": plan_id, "erased": counts}


def rows(sql, params=()):
    with PLATFORM.connect() as conn:
        cur = conn.execute(sql, params)
        cols = [c.name for c in cur.description]
        return [{k: (v.isoformat() if isinstance(v, datetime.datetime) else v) for k, v in zip(cols, r)} for r in cur]


class Handler(http.server.BaseHTTPRequestHandler):
    def answer(self, status, body):
        data = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def body(self):
        return json.loads(self.rfile.read(int(self.headers.get("content-length", 0))) or b"{}")

    def do_GET(self):
        path = urllib.parse.urlparse(self.path).path
        if path == "/health":
            return self.answer(200, {"ok": True, "mode": mode()})
        if path == "/lists/vips":
            return self.answer(200, rows("select email, first_name, last_name, orders, notes from vips order by email"))
        if path == "/lists/leads":
            return self.answer(200, rows("select email, first_name, last_name, source, submission, crm_contact, created_at "
                                         "from leads order by created_at"))
        if path == "/forms/responses":
            return self.answer(200, rows("select submission_id, email, first_name, last_name, how_did_you_hear, received_at, "
                                         "origin from responses order by received_at"))
        self.answer(404, {"error": "no such path"})

    def do_POST(self):
        path = urllib.parse.urlparse(self.path).path
        try:
            if path == "/forms/signup":
                return self.answer(*handle_signup(self.body()))
            if path == "/jobs/vips":
                n, changed = compute_vips()
                return self.answer(200, {"vips": n, "changed": changed})
            if path == "/admin/import":
                return self.answer(200, import_records(self.body()))
            if path == "/person/erase":
                return self.answer(*erase(self.body()))
            if path == "/admin/follow-notes":
                return self.answer(200, {"followed": follow_notes()})
            self.answer(404, {"error": "no such path"})
        except Exception as e:  # noqa: BLE001
            audit("error", path=path, error=f"{type(e).__name__}: {e}")
            self.answer(500, {"error": "failed; please retry"})

    def do_PATCH(self):
        path = urllib.parse.urlparse(self.path).path
        try:
            if path.startswith("/lists/vips/"):
                email = norm_email(urllib.parse.unquote(path[len("/lists/vips/"):]))
                return self.answer(*patch_note(email, self.body().get("notes")))
            self.answer(404, {"error": "no such path"})
        except Exception as e:  # noqa: BLE001
            audit("error", path=path, error=f"{type(e).__name__}: {e}")
            self.answer(500, {"error": "failed; please retry"})

    def log_message(self, *args):
        pass


if __name__ == "__main__":
    threading.Thread(target=background, daemon=True).start()
    print(f"owned lists service on :{PORT} (mode {mode()})", flush=True)
    http.server.ThreadingHTTPServer(("0.0.0.0", PORT), Handler).serve_forever()
