#!/usr/bin/env python3
"""The Stripe round's scenario, with its answer key (docs/plans/saas-plateau.md): a small business's
use of Stripe, in test mode, on throwaway data, recorded through the egress recorder.

    python3 testco/saas/stripe_scenario.py      # needs observe-egress up, and STRIPE_SECRET_KEY (sk_test_) in testco/secrets/secrets.env

What the "company" does (its own calls, through the recorder, as any company code would):
  a product and two prices (one-off, monthly); three customers; a payment that succeeds, one that's
  declined then paid with another card, a refund; an invoice made, finalised and paid; a monthly
  subscription on a test clock, whose card later starts failing.
What Stripe does by itself (no call from the company): the test clock moves a month, twice; Stripe
  renews the subscription (a new invoice, paid), then the renewal fails on the failing card (the
  invoice open, the subscription past due), and retries on its own schedule. This is the vendor
  logic Optum can only see through the event feed, never in the company's traffic.

The answer key (testco/data/saas/stripe/<run>/answer_key.json):
  - every call the company made, by operation, and every object it made;
  - each object's lifecycle as Stripe reports it;
  - Stripe's own writes, from its event feed (the ground truth for "writes explained"), each with
    whether a company call caused it, or Stripe did it by itself.

The setup's and the answer key's own reads carry the harness header, so they aren't learnt as the
company's traffic. Everything made is in test mode, tagged with the run, and the test clock (with
everything on it) is deleted at the end.
"""
import datetime
import json
import os
import re
import ssl
import sys
import time

import requests

HERE = os.path.dirname(os.path.abspath(__file__))
TESTCO = os.path.dirname(HERE)
SECRETS = os.path.join(TESTCO, "secrets", "secrets.env")
CA = os.path.join(TESTCO, "secrets", "mitmproxy", "mitmproxy-ca-cert.pem")
API = "https://api.stripe.com/v1"
PROXY = {"https": "http://127.0.0.1:8888"}
HARNESS = {"X-Optum-Harness": "testco"}


def secret(name):
    for line in open(SECRETS):
        m = re.match(rf'\s*{name}\s*=\s*"?([^"\s]+)', line)
        if m:
            return m.group(1)
    raise SystemExit(f"{name} isn't in {SECRETS}")


def form(data, prefix=""):
    """Stripe's form encoding: nested keys as a[b][c], lists as a[0][b]."""
    out = []
    items = data.items() if isinstance(data, dict) else enumerate(data)
    for k, v in items:
        key = f"{prefix}[{k}]" if prefix else str(k)
        if isinstance(v, (dict, list)):
            out += form(v, key)
        elif v is not None:
            out.append((key, "true" if v is True else "false" if v is False else str(v)))
    return out


class Stripe:
    def __init__(self, key, run):
        if not key.startswith("sk_test_"):
            raise SystemExit("not a test-mode key (sk_test_): refusing to run against live Stripe")
        self.s = requests.Session()
        self.s.auth = (key, "")
        self.s.proxies = PROXY
        self.s.verify = CA
        self.run = run
        self.calls = []  # the company's calls: (method, template, purpose) and the truth Stripe answered with
        self.setup_requests, self.outside_requests = set(), set()
        self.outside = requests.Session()  # around the recorder: a person in Stripe's dashboard, another integration
        self.outside.auth = (key, "")

    def call(self, method, path, data=None, purpose="", harness=False, idem=None, ok=(200,), outside=False):
        headers = dict(HARNESS) if harness else {}
        if idem:
            headers["Idempotency-Key"] = f"{self.run}-{idem}"
        session = self.outside if outside else self.s
        r = session.request(method, API + path, data=form(data) if data and method != "GET" else None,
                            params=form(data) if data and method == "GET" else None, headers=headers, timeout=60)
        rid = r.headers.get("Request-Id")
        if harness:
            self.setup_requests.add(rid)
        elif outside:
            self.outside_requests.add(rid)
        else:
            body = r.json() if r.content else {}
            template = method + " " + re.sub(r"/(cus|pi|in|sub|re|prod|price|clock|pm|ii|cbtxn|co|promo|seti)_[A-Za-z0-9]+", "/{}", "/v1" + path)
            segs = path.strip("/").split("/")
            # The truth of what the call acted on, from Stripe's answer: /x/{id}/verb answering with that
            # same id is an action on x; anything else is the last named segment.
            same = len(segs) >= 3 and isinstance(body, dict) and body.get("id") == segs[-2]
            named = [seg for seg in template.split(" ", 1)[1].split("/") if seg and seg not in ("v1", "{}")]
            self.calls.append({"method": method, "operation": template, "purpose": purpose, "status": r.status_code, "request": rid,
                               "object": body.get("object") if isinstance(body, dict) else None,
                               "resource": (named[-2] if same and len(named) >= 2 else named[-1]) if named else ""})
        if r.status_code not in ok:
            raise SystemExit(f"{method} {path} ({purpose or 'setup'}): {r.status_code} {r.text[:300]}")
        return r.status_code, r.json()


def main():
    run = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    st = Stripe(secret("STRIPE_SECRET_KEY"), run)
    tag = {"optum_run": run}
    made = {"products": [], "prices": [], "customers": [], "payment_intents": [], "refunds": [], "invoices": [], "subscriptions": [], "test_clocks": []}
    t0 = time.time()

    # --- the company's own calls ---------------------------------------------------------------------
    _, prod = st.call("POST", "/products", {"name": "Drill widget", "metadata": tag}, "a product to sell", idem="prod")
    made["products"].append(prod["id"])
    _, one_off = st.call("POST", "/prices", {"product": prod["id"], "unit_amount": 2500, "currency": "usd", "metadata": tag}, "a one-off price", idem="price1")
    _, monthly = st.call("POST", "/prices", {"product": prod["id"], "unit_amount": 900, "currency": "usd", "recurring": {"interval": "month"},
                                             "metadata": tag}, "a monthly price", idem="price2")
    made["prices"] += [one_off["id"], monthly["id"]]

    customers = []
    for i in range(3):
        _, c = st.call("POST", "/customers", {"name": f"Drill customer {i + 1}", "email": f"drill{i + 1}.{run.lower()}@example.com",
                                             "metadata": tag}, "a customer", idem=f"cus{i}")
        customers.append(c["id"])
    made["customers"] += customers

    # A payment that succeeds.
    _, pi1 = st.call("POST", "/payment_intents", {"amount": 2500, "currency": "usd", "customer": customers[0], "payment_method": "pm_card_visa",
                                                 "automatic_payment_methods": {"enabled": True, "allow_redirects": "never"}, "confirm": True, "metadata": tag}, "a card payment", idem="pi1")
    # One declined, then paid with another card.
    _, pi2 = st.call("POST", "/payment_intents", {"amount": 2500, "currency": "usd", "customer": customers[1], "automatic_payment_methods": {"enabled": True, "allow_redirects": "never"},
                                                 "metadata": tag}, "a payment, created", idem="pi2")
    st.call("POST", f"/payment_intents/{pi2['id']}/confirm", {"payment_method": "pm_card_chargeDeclined"}, "confirmed with a card that's declined",
            ok=(402,))
    st.call("POST", f"/payment_intents/{pi2['id']}/confirm", {"payment_method": "pm_card_visa"}, "confirmed again with another card", idem="pi2b")
    made["payment_intents"] += [pi1["id"], pi2["id"]]
    # A refund of the first.
    _, rf = st.call("POST", "/refunds", {"payment_intent": pi1["id"], "metadata": tag}, "a refund", idem="re1")
    made["refunds"].append(rf["id"])
    # An invoice: an item, the invoice, finalised, paid.
    st.call("POST", "/invoiceitems", {"customer": customers[2], "pricing": {"price": one_off["id"]}, "metadata": tag}, "an invoice line", idem="ii1")
    _, inv = st.call("POST", "/invoices", {"customer": customers[2], "collection_method": "send_invoice", "days_until_due": 30,
                                          "pending_invoice_items_behavior": "include", "metadata": tag}, "an invoice", idem="in1")
    st.call("POST", f"/invoices/{inv['id']}/finalize", None, "the invoice finalised")
    st.call("POST", f"/invoices/{inv['id']}/pay", {"paid_out_of_band": True}, "marked paid (a bank transfer)")
    made["invoices"].append(inv["id"])
    # Reads the company makes.
    st.call("GET", f"/customers/{customers[0]}", None, "look up a customer")
    st.call("GET", "/payment_intents", {"customer": customers[1], "limit": 10}, "list a customer's payments")

    # --- a subscription on a test clock, and Stripe's own logic ---------------------------------------
    now = int(time.time())
    _, clock = st.call("POST", "/test_helpers/test_clocks", {"frozen_time": now, "name": f"drill {run}"}, "a test clock (setup)", harness=True)
    made["test_clocks"].append(clock["id"])
    _, sc = st.call("POST", "/customers", {"name": "Drill subscriber", "email": f"sub.{run.lower()}@example.com", "test_clock": clock["id"],
                                          "payment_method": "pm_card_visa", "invoice_settings": {"default_payment_method": "pm_card_visa"},
                                          "metadata": tag}, "a subscriber", idem="cus-sub")
    # pm_card_visa is attached as a copy: read back the customer's own default payment method.
    _, sc = st.call("GET", f"/customers/{sc['id']}", None, "the subscriber, read back", harness=True)
    _, sub = st.call("POST", "/subscriptions", {"customer": sc["id"], "items": [{"price": monthly["id"]}], "metadata": tag},
                     "a monthly subscription", idem="sub1")
    made["subscriptions"].append(sub["id"])

    def advance(to):
        st.call("POST", f"/test_helpers/test_clocks/{clock['id']}/advance", {"frozen_time": to}, "move the test clock (setup)", harness=True)
        for _ in range(60):
            _, c = st.call("GET", f"/test_helpers/test_clocks/{clock['id']}", None, "", harness=True)
            if c["status"] == "ready":
                return
            time.sleep(2)
        raise SystemExit("the test clock didn't settle")

    advance(now + 32 * 86400)  # a month on: Stripe renews and charges the card itself
    # The card starts failing: the company switches the subscriber to a card that attaches but declines.
    _, bad = st.call("POST", "/payment_methods", {"type": "card", "card": {"token": "tok_chargeCustomerFail"}}, "a new card", idem="pm-bad")
    st.call("POST", f"/payment_methods/{bad['id']}/attach", {"customer": sc["id"]}, "attached to the subscriber", idem="pm-bad-attach")
    st.call("POST", f"/customers/{sc['id']}", {"invoice_settings": {"default_payment_method": bad["id"]}}, "made the default", idem="cus-sub-pm")
    advance(now + 63 * 86400)  # another month: the renewal fails; Stripe retries on its own

    # --- the answer key ----------------------------------------------------------------------------
    def read(path, params=None):
        return st.call("GET", path, params, "", harness=True)[1]
    lifecycles = {}
    for pid in made["payment_intents"]:
        lifecycles[pid] = {"kind": "payment_intent", "status": read(f"/payment_intents/{pid}")["status"]}
    for iid in made["invoices"]:
        lifecycles[iid] = {"kind": "invoice", "status": read(f"/invoices/{iid}")["status"]}
    s = read(f"/subscriptions/{sub['id']}")
    lifecycles[sub["id"]] = {"kind": "subscription", "status": s["status"]}
    renewals = read("/invoices", {"subscription": sub["id"], "limit": 10})["data"]
    # Stripe's own record of what happened: its events since the run began (test mode keeps 30 days).
    events, after = [], None
    while True:
        page = read("/events", {"limit": 100, "created": {"gte": int(t0) - 5}, **({"starting_after": after} if after else {})})
        events += page["data"]
        if not page.get("has_more"):
            break
        after = page["data"][-1]["id"]
    mine = set(sum(made.values(), [])) | {sc["id"], bad["id"]} | {r["id"] for r in renewals}
    by_type, vendor = {}, []
    for e in events:
        obj = e["data"]["object"]
        if obj.get("id") not in mine and obj.get("customer") not in set(customers) | {sc["id"]} and obj.get("subscription") != sub["id"]:
            continue  # not this run's
        caused = "a company call" if (e.get("request") or {}).get("id") else "Stripe by itself"
        by_type.setdefault(e["type"], {"events": 0, "by_company_call": 0, "by_stripe": 0})
        by_type[e["type"]]["events"] += 1
        by_type[e["type"]]["by_company_call" if caused == "a company call" else "by_stripe"] += 1
        if caused == "Stripe by itself":
            vendor.append({"type": e["type"], "object": obj.get("object"), "id": obj.get("id")})
    ops = {}
    for c in st.calls:
        ops.setdefault(c["operation"], {"calls": 0, "purposes": set(), "statuses": set()})
        ops[c["operation"]]["calls"] += 1
        ops[c["operation"]]["purposes"].add(c["purpose"])
        ops[c["operation"]]["statuses"].add(c["status"])
    key = {
        "answer_key_version": "0.1",
        "tool": "stripe", "run": run, "mode": "test",
        "window": [datetime.datetime.fromtimestamp(t0, datetime.timezone.utc).isoformat(timespec="seconds"),
                   datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds")],
        "operations": {k: {"calls": v["calls"], "purposes": sorted(v["purposes"]), "statuses": sorted(v["statuses"])} for k, v in sorted(ops.items())},
        "objects_made": {k: len(v) for k, v in made.items()},
        "lifecycles": lifecycles,
        "subscription": {"status": s["status"], "renewal_invoices": [{"status": r["status"], "billing_reason": r.get("billing_reason"),
                                                                      "attempt_count": r.get("attempt_count")} for r in renewals]},
        "events": {"by_type": by_type,
                   "rule": "an event with a request id was caused by a company call; without one, Stripe did it by itself (a renewal, a retry, a status change)"},
        "vendor_logic": {"writes_by_stripe_itself": len(vendor), "sample": vendor[:20],
                         "expected": "renewal invoices made, finalised and charged by Stripe; the failed renewal's retries; the subscription moved to past_due: none of it in the company's traffic"},
    }
    out_dir = os.path.join(TESTCO, "data", "saas", "stripe", run)
    os.makedirs(out_dir, exist_ok=True)
    json.dump(key, open(os.path.join(out_dir, "answer_key.json"), "w"), indent=1)

    # --- clean up: the test clock takes its customer and subscription with it -------------------------
    st.call("DELETE", f"/test_helpers/test_clocks/{clock['id']}", None, "clean up (setup)", harness=True)
    for cid in customers:
        st.call("DELETE", f"/customers/{cid}", None, "clean up (setup)", harness=True)
    st.call("POST", f"/products/{prod['id']}", {"active": False}, "clean up (setup)", harness=True)
    print(f"run {run}: {sum(v['calls'] for v in key['operations'].values())} company calls over {len(key['operations'])} operations; "
          f"{sum(v['events'] for v in by_type.values())} events, {len(vendor)} by Stripe itself; "
          f"subscription {s['status']}, renewals {[r['status'] for r in renewals]}; answer key: {out_dir}/answer_key.json")


if __name__ == "__main__":
    main()
