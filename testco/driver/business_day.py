#!/usr/bin/env python3
"""A day of trading at the test company: new orders, card charges, payment events; sign-ups through
the website form; staff writing notes on VIPs.

    docker compose exec driver python /driver/business_day.py [--orders 20] [--seed 7]
    docker compose exec company python nightly_sync.py      # the company's own nightly run, if wanted

Each order: placed in the shop (pending), charged through payments, and the "charge succeeded"
event sent to the payments webhook, which marks it paid. Then the glue takes over: the n8n flow
(every 5 minutes), or the company's nightly script if it's run (in the company's container, so
its traffic is recorded as the company's). Every new order is
written to /data/live_orders.json, so check_glue.py can confirm each ends up completed with one
invoice. Not the company's code (so it's kept out of company/, which Optum analyses): a stand-in
for its customers and Stripe.
"""
import argparse
import json
import os
import random

import sys

import requests

sys.path.insert(0, "/company")
from common import HOOKS, PAYMENTS, PAYMENTS_KEY, SHEETS, SHOP, SHOP_AUTH, tool_tokens

LIVE = "/data/live_orders.json"
LEADS = "/data/live_leads.json"
FORM_ENDPOINTS = "/data/form_endpoints"  # where the website form posts: written by stages/stage2.py
NOTES_LOG = "/data/live_notes.json"  # every note staff wrote, for the checks
NOTES_TARGET = "/data/vip_notes_target"  # where staff keep VIP notes: "sheets" or a URL (stages/stage2.py)
FIRST = ["Ava", "Ben", "Cara", "Dev", "Ella", "Finn", "Gita", "Hugo", "Isla", "Jon", "Kemi", "Liam", "Maya", "Noor",
         "Owen", "Pia", "Ravi", "Sara", "Tom", "Uma", "Vic", "Wren", "Yara", "Zac"]
LAST = ["Shaw", "Patel", "Nowak", "Reid", "Hughes", "Costa", "Byrne", "Ahmed", "Lund", "Moreau", "Price", "Tran"]
SOURCES = ["search", "ad", "friend", "social", "newsletter"]
ENDPOINTS = "/data/stripe_endpoints"  # one URL per line; written by stages/stage1.py


def endpoints():
    try:
        urls = [u.strip() for u in open(ENDPOINTS) if u.strip()]
    except OSError:
        urls = []
    return urls or [HOOKS + "/stripe-events"]


def deliver(url, event):
    """Like Stripe: an endpoint that answers 409 or 5xx (or doesn't answer) gets the event again, with
    backoff, a few times; the status of the last try is returned."""
    import time
    status = 0
    for wait in (0, 1, 2, 4, 8):
        time.sleep(wait)
        try:
            status = requests.post(url, json=event, timeout=60).status_code
        except requests.RequestException:
            status = 0
        if 200 <= status < 300:
            break
    return status


def form_endpoints():
    try:
        urls = [u.strip() for u in open(FORM_ENDPOINTS) if u.strip()]
    except OSError:
        urls = []
    if urls:
        return urls
    t = tool_tokens()["forms"]
    return [f"http://forms.testco.internal:8086/api/v2/public/shared-view/{t['form']}/rows"]


def submit(url, answers, submission):
    """The website form posts the answers: to the forms tool's public form (multipart, as its embed
    does), or to the owned service (JSON, with the browser's submission id so a double click counts once)."""
    if "/public/shared-view/" in url:
        r = requests.post(url, files={"data": (None, json.dumps(answers))}, timeout=60)
    else:
        r = requests.post(url, json={**answers, "submission_id": submission}, timeout=60)
    return r.status_code


def sign_ups(rng, n, customers, day):
    """People signing up through the website form: mostly new people, some existing customers (who must
    not become a second contact), one typing their email with capitals and a stray space."""
    leads = json.load(open(LEADS)) if os.path.exists(LEADS) else []
    for i in range(n):
        if customers and rng.random() < 0.3:
            c = rng.choice(customers)
            answers = {"first_name": c["first_name"], "last_name": c["last_name"], "email": c["email"]}
            kind = "customer"
        else:
            f, l = rng.choice(FIRST), rng.choice(LAST)
            answers = {"first_name": f, "last_name": l, "email": f"{f}.{l}.{day}{i}@signup.example.org".lower()}
            kind = "new"
        typed = answers["email"]
        if i == 0:
            typed = " " + typed[0].upper() + typed[1:]  # as typed into the form: still the same person
        answers = {**answers, "email": typed, "how_did_you_hear": rng.choice(SOURCES)}
        submission = f"sub-{day}-{i}"
        statuses = [submit(u, answers, submission) for u in form_endpoints()]
        leads.append({"submission": submission, "email": answers["email"].strip().lower(), "kind": kind,
                      "statuses": statuses})
    json.dump(leads, open(LEADS, "w"), indent=1)
    return n


def vip_notes(rng, n, day):
    """Staff writing a note on a VIP, wherever the VIP list is kept (the spreadsheet, or the owned service)."""
    try:
        target = open(NOTES_TARGET).read().strip()
    except OSError:
        target = "sheets"
    t = tool_tokens()["sheets"]
    auth = {"Authorization": "Bearer " + t["key"]}
    if target == "sheets":
        rows = requests.get(f"{SHEETS}/docs/{t['doc']}/tables/VIPs/records", headers=auth, timeout=60).json()["records"]
    else:
        rows = [{"id": v["email"], "fields": v} for v in requests.get(target, timeout=60).json()]
    log = json.load(open(NOTES_LOG)) if os.path.exists(NOTES_LOG) else []
    for row in rng.sample(rows, min(n, len(rows))):
        note = f"called on day {day}: " + rng.choice(["happy", "wants the new range", "moved house", "prefers email"])
        log.append({"email": (row["fields"].get("email") or "").strip().lower(), "notes": note, "where": target})
        if target == "sheets":
            requests.patch(f"{SHEETS}/docs/{t['doc']}/tables/VIPs/records", headers=auth, timeout=60,
                           json={"records": [{"id": row["id"], "fields": {"notes": note}}]}).raise_for_status()
        else:
            requests.patch(f"{target}/{row['id']}", json={"notes": note}, timeout=60).raise_for_status()
    json.dump(log, open(NOTES_LOG, "w"), indent=1)
    return min(n, len(rows))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--orders", type=int, default=20)
    ap.add_argument("--signups", type=int, default=0, help="people signing up through the website form")
    ap.add_argument("--notes", type=int, default=0, help="VIP notes staff write")
    ap.add_argument("--seed", type=int, default=7)
    a = ap.parse_args()
    rng = random.Random(a.seed)
    customers = requests.get(SHOP + "/customers", params={"per_page": 100}, auth=SHOP_AUTH, timeout=60).json()
    if a.signups:
        print(f"sign-ups: {sign_ups(rng, a.signups, customers, a.seed)} through the website form")
    if a.notes:
        print(f"vip notes: {vip_notes(rng, a.notes, a.seed)} written by staff")
    products = requests.get(SHOP + "/products", params={"per_page": 20}, auth=SHOP_AUTH, timeout=60).json()
    live = json.load(open(LIVE)) if os.path.exists(LIVE) else []
    for _ in range(a.orders):
        c = rng.choice(customers)
        items = [{"product_id": p["id"], "quantity": rng.randint(1, 3)} for p in rng.sample(products, rng.randint(1, 3))]
        order = requests.post(SHOP + "/orders", auth=SHOP_AUTH, timeout=60, json={
            "customer_id": c["id"], "status": "pending", "currency": "GBP", "billing": c["billing"], "line_items": items}).json()
        cents = round(float(order["total"]) * 100)
        charge = requests.post(PAYMENTS + "/v1/charges", auth=(PAYMENTS_KEY, ""), timeout=60, data={
            "amount": cents, "currency": "gbp", "source": "tok_visa", "receipt_email": c["email"],
            "metadata[order_id]": order["id"]}).json()
        event = {"type": "charge.succeeded", "data": {"object": {"id": charge["id"], "amount": cents,
                                                                 "metadata": {"order_id": str(order["id"])}}}}
        # Stripe sends each event to every endpoint the company has configured (data/stripe_endpoints).
        statuses = [deliver(url, event) for url in endpoints()]
        hook = type("R", (), {"status_code": max(statuses) if statuses else 0})
        live.append({"order": order["id"], "email": c["email"], "total_cents": cents, "charge": charge["id"],
                     "webhook_status": hook.status_code})
    json.dump(live, open(LIVE, "w"), indent=1)
    print(f"business day: {a.orders} orders placed, charged and paid ({len(live)} live orders in all)")


if __name__ == "__main__":
    main()
