#!/usr/bin/env python3
"""The Stripe round's second scenario (B), held out from round 1's fixes: other operations, other
lifecycles, a call made around the recorder, and other vendor logic (docs/plans/saas-plateau.md).

    python3 testco/saas/stripe_scenario_b.py        # needs observe-egress up, STRIPE_SECRET_KEY (sk_test_)

What it stresses:
  - a sub-collection, not an action: POST /customers/{id}/balance_transactions answers with a new
    record, so it is its own resource;
  - actions with other verbs: a payment cancelled, a subscription cancelled (DELETE);
  - an idempotent retry: the same refund sent twice with one Idempotency-Key makes one refund;
  - a call around the recorder (a person in Stripe's dashboard): its writes carry a request id the
    recordings never saw;
  - Stripe's own logic: a subscription's free trial ends on a test clock, and Stripe charges it.

The answer key (testco/data/saas/stripe/<run>/answer_key.json, version 0.2) takes its truths from
Stripe's own answers: each operation's resource from the record it answered with, each event's cause
from its request id (the company's recorded calls, the outside calls, the setup's, or none: Stripe).
"""
import datetime
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from stripe_scenario import TESTCO, Stripe, secret  # noqa: E402

PATH_NAME = {"test_helpers.test_clock": "test_clocks", "customer_balance_transaction": "balance_transactions"}


def main():
    run = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ") + "-b"
    st = Stripe(secret("STRIPE_SECRET_KEY"), run)
    tag = {"optum_run": run}
    t0 = time.time()

    _, prod = st.call("POST", "/products", {"name": "Drill gadget", "metadata": tag}, "a product", idem="prod")
    _, price = st.call("POST", "/prices", {"product": prod["id"], "unit_amount": 4000, "currency": "usd", "metadata": tag}, "a price", idem="price")
    _, monthly = st.call("POST", "/prices", {"product": prod["id"], "unit_amount": 1500, "currency": "usd", "recurring": {"interval": "month"},
                                             "metadata": tag}, "a monthly price", idem="monthly")
    _, a = st.call("POST", "/customers", {"name": "Drill buyer", "email": f"buyer.{run.lower()}@example.com", "metadata": tag}, "a customer", idem="cus-a")
    st.call("POST", f"/customers/{a['id']}", {"description": "prefers email"}, "a customer updated")
    st.call("POST", "/coupons", {"percent_off": 10, "duration": "once", "metadata": tag}, "a coupon", idem="coupon")

    # A payment cancelled before it's paid; another paid, then refunded in part, the refund retried.
    _, p1 = st.call("POST", "/payment_intents", {"amount": 4000, "currency": "usd", "customer": a["id"],
                                                "automatic_payment_methods": {"enabled": True, "allow_redirects": "never"}, "metadata": tag},
                    "a payment", idem="pi1")
    st.call("POST", f"/payment_intents/{p1['id']}/cancel", {"cancellation_reason": "requested_by_customer"}, "the payment cancelled")
    _, p2 = st.call("POST", "/payment_intents", {"amount": 4000, "currency": "usd", "customer": a["id"], "payment_method": "pm_card_visa",
                                                "confirm": True, "automatic_payment_methods": {"enabled": True, "allow_redirects": "never"},
                                                "metadata": tag}, "a paid payment", idem="pi2")
    for _ in range(2):  # the same refund twice, one key: Stripe makes one
        st.call("POST", "/refunds", {"payment_intent": p2["id"], "amount": 1500, "metadata": tag}, "a partial refund (sent twice)", idem="re-part")

    # A sub-collection: a credit on the customer's balance is a record of its own.
    st.call("POST", f"/customers/{a['id']}/balance_transactions", {"amount": -500, "currency": "usd", "description": "goodwill credit"},
            "a credit on the customer's balance", idem="cbt")
    st.call("GET", f"/customers/{a['id']}/balance_transactions", {"limit": 10}, "the customer's balance history")

    # A subscription cancelled by the company.
    _, b = st.call("POST", "/customers", {"name": "Drill short subscriber", "email": f"short.{run.lower()}@example.com",
                                         "payment_method": "pm_card_visa", "invoice_settings": {"default_payment_method": "pm_card_visa"},
                                         "metadata": tag}, "a subscriber", idem="cus-b")
    _, s1 = st.call("POST", "/subscriptions", {"customer": b["id"], "items": [{"price": monthly["id"]}], "metadata": tag},
                    "a subscription", idem="sub1")
    st.call("DELETE", f"/subscriptions/{s1['id']}", None, "the subscription cancelled")

    # Around the recorder: someone in Stripe's dashboard edits a customer and a price.
    st.call("POST", f"/customers/{a['id']}", {"description": "edited in the dashboard"}, outside=True)
    st.call("POST", f"/prices/{price['id']}", {"nickname": "renamed in the dashboard"}, outside=True)

    # Stripe's own logic: a free trial ends, and Stripe charges the card.
    now = int(time.time())
    _, clock = st.call("POST", "/test_helpers/test_clocks", {"frozen_time": now, "name": f"drill {run}"}, harness=True)
    _, c = st.call("POST", "/customers", {"name": "Drill trialist", "email": f"trial.{run.lower()}@example.com", "test_clock": clock["id"],
                                         "payment_method": "pm_card_visa", "invoice_settings": {"default_payment_method": "pm_card_visa"},
                                         "metadata": tag}, "a trialist", idem="cus-c")
    _, s2 = st.call("POST", "/subscriptions", {"customer": c["id"], "items": [{"price": monthly["id"]}], "trial_period_days": 7, "metadata": tag},
                    "a subscription with a 7-day trial", idem="sub2")
    st.call("POST", f"/test_helpers/test_clocks/{clock['id']}/advance", {"frozen_time": now + 9 * 86400}, harness=True)
    for _ in range(60):
        if st.call("GET", f"/test_helpers/test_clocks/{clock['id']}", None, harness=True)[1]["status"] == "ready":
            break
        time.sleep(2)

    # --- the answer key ----------------------------------------------------------------------------
    def read(path, params=None):
        return st.call("GET", path, params, harness=True)[1]
    statuses = {"payment_intents": {read(f"/payment_intents/{p1['id']}")["status"], read(f"/payment_intents/{p2['id']}")["status"]},
                "subscriptions": {read(f"/subscriptions/{s1['id']}")["status"], read(f"/subscriptions/{s2['id']}")["status"]},
                "refunds": {r["status"] for r in read("/refunds", {"payment_intent": p2["id"]})["data"]}}
    refunds = len(read("/refunds", {"payment_intent": p2["id"]})["data"])
    t1 = time.time()
    events, after = [], None
    while True:
        page = read("/events", {"limit": 100, "created": {"gte": int(t0) - 2}, **({"starting_after": after} if after else {})})
        events += page["data"]
        if not page.get("has_more"):
            break
        after = page["data"][-1]["id"]
    company = {c["request"] for c in st.calls}
    by_type = {}
    for e in events:
        req = (e.get("request") or {}).get("id")
        cause = ("company" if req in company else "outside" if req in st.outside_requests else "setup" if req in st.setup_requests
                 else "tool" if not req else "other")
        by_type.setdefault(e["type"], {"company": 0, "outside": 0, "setup": 0, "tool": 0, "other": 0})[cause] += 1
    ops = {}
    for call in st.calls:
        o = ops.setdefault(call["operation"], {"calls": 0, "purposes": set(), "statuses": set(), "resource": call["resource"]})
        o["calls"] += 1
        o["purposes"].add(call["purpose"])
        o["statuses"].add(call["status"])
    key = {"answer_key_version": "0.2", "tool": "stripe", "run": run, "mode": "test", "scenario": "b",
           "window": [datetime.datetime.fromtimestamp(t0, datetime.timezone.utc).isoformat(timespec="seconds"),
                      datetime.datetime.fromtimestamp(t1, datetime.timezone.utc).isoformat(timespec="seconds")],
           "operations": {k: {"calls": v["calls"], "purposes": sorted(v["purposes"]), "statuses": sorted(v["statuses"]), "resource": v["resource"]}
                          for k, v in sorted(ops.items())},
           "statuses": {k: sorted(v) for k, v in statuses.items()},
           "idempotency": {"refund_sent": 2, "refunds_made": refunds},
           "events": {"by_type": by_type, "rule": "an event's cause is its request: one of the company's recorded calls, a call made "
                                                  "around the recorder (outside), the setup's, or none (Stripe by itself)"}}
    out_dir = os.path.join(TESTCO, "data", "saas", "stripe", run)
    os.makedirs(out_dir, exist_ok=True)
    json.dump(key, open(os.path.join(out_dir, "answer_key.json"), "w"), indent=1)

    st.call("DELETE", f"/test_helpers/test_clocks/{clock['id']}", None, harness=True)
    for cid in (a["id"], b["id"]):
        st.call("DELETE", f"/customers/{cid}", None, harness=True)
    st.call("POST", f"/products/{prod['id']}", {"active": False}, harness=True)
    tot = {k: sum(v[k] for v in by_type.values()) for k in ("company", "outside", "setup", "tool", "other")}
    print(f"run {run}: {len(st.calls)} company calls over {len(ops)} operations; events {tot}; statuses {key['statuses']}; "
          f"refunds made from 2 sends: {refunds}; answer key: {out_dir}/answer_key.json")


if __name__ == "__main__":
    main()
