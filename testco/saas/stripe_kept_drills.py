#!/usr/bin/env python3
"""The kept-service toolkit (optum_platform.kept, docs/plans/kept-services.md) drilled against the REAL
Stripe API in test mode: Stripe as the kept SaaS, a scratch database (made and dropped here, inside the
owned container's Postgres) for the toolkit's own tables.

    python3 testco/saas/stripe_kept_drills.py     # needs observe-egress up, STRIPE_SECRET_KEY (sk_test_) in testco/secrets/secrets.env,
                                                  # and psycopg + requests importable (a venv with `pip install "psycopg[binary]" requests`)

  idempotent  the same write sent three times with one Idempotency-Key lands once (one customer); the
              key reused with other parameters is refused
  inbox       the events of the run delivered three times, in reverse order the second time: each stored once
  reconcile   changes made while "every webhook was dropped": a changed-since pass over the events list
              (created[gte]) finds every one; a second pass loses nothing
  echo        the service's own write comes back in the events and is skipped as its echo; a change made
              after it around the recorder (a separate session, no proxy) is handled, whether it touches
              the written field or another one after the echo slack
  limits      a burst past test mode's 25 requests a second: raw 429s counted, then the same burst through
              call_with_backoff completes without losing a call
  version     contracts recorded under a pinned old API version, checked against the account's current
              one: the removed and renamed fields are caught; version_warnings flags the pin that's not
              the answered version; every drill request pins the version
  saga        payment, refund, then a step that fails: compensated and audited (a refund can't be taken
              back: that undo fails, audited, for a person)

Test mode only (the key must start sk_test_). Everything made is tagged with the run id and cleaned up
(customers deleted, products and prices deactivated). Every request carries the harness header, so none
of it is learnt as the company's traffic. The key is read from the secrets file and never printed.
"""
import concurrent.futures
import datetime
import json
import os
import re
import shlex
import subprocess
import sys
import threading
import time

import requests

HERE = os.path.dirname(os.path.abspath(__file__))
TESTCO = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(os.path.dirname(TESTCO), "Core", "platform", "python"))
from optum_platform import Platform  # noqa: E402
from optum_platform.kept import Kept, RateLimited, call_with_backoff, contract_diff, version_warnings, _shape  # noqa: E402

COMPOSE = ["docker", "compose", "-f", os.path.join(TESTCO, "compose.yaml")]
DB = "stripe_kept_drill"
API = "https://api.stripe.com/v1"
PROXY = {"https": "http://127.0.0.1:8888"}
HARNESS = {"X-Optum-Harness": "testco"}
OLD_VERSION = "2024-06-20"  # a version from before the 2026-11-18 changes (and before invoice items moved to `pricing`)


def secrets_dir():
    here = os.path.join(TESTCO, "secrets")
    if os.path.isdir(here):
        return here
    marker = os.sep + ".claude" + os.sep + "worktrees" + os.sep  # a worktree: the shared checkout holds the secrets
    if marker in TESTCO + os.sep:
        return os.path.join(TESTCO.split(marker)[0], "testco", "secrets")
    return here


def secret(name):
    for line in open(os.path.join(secrets_dir(), "secrets.env")):
        m = re.match(rf'\s*{name}\s*=\s*"?([^"\s]+)', line)
        if m:
            return m.group(1)
    raise SystemExit(f"{name} isn't in the secrets file")


def form(data, prefix=""):
    out = []
    for k, v in (data.items() if isinstance(data, dict) else enumerate(data)):
        key = f"{prefix}[{k}]" if prefix else str(k)
        if isinstance(v, (dict, list)):
            out += form(v, key)
        elif v is not None:
            out.append((key, "true" if v is True else "false" if v is False else str(v)))
    return out


def iso(epoch):
    return datetime.datetime.fromtimestamp(epoch, datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


class Api:
    """Stripe in test mode, one session per thread. `outside` skips the egress recorder (a change made
    around it, as a person in the dashboard would)."""

    def __init__(self, key, pin, outside=False):
        if not key.startswith("sk_test_"):
            raise SystemExit("not a test-mode key (sk_test_): refusing to run against live Stripe")
        self.key, self.pin, self.outside = key, pin, outside
        self.local = threading.local()
        self.warnings, self.requests = [], 0

    def session(self):
        if not hasattr(self.local, "s"):
            s = requests.Session()
            s.auth = (self.key, "")
            if not self.outside:
                s.proxies = PROXY
                s.verify = os.path.join(secrets_dir(), "mitmproxy", "mitmproxy-ca-cert.pem")
            self.local.s = s
        return self.local.s

    def req(self, method, path, data=None, version="pin", idem=None):
        headers = dict(HARNESS)
        v = self.pin if version == "pin" else version
        if v:
            headers["Stripe-Version"] = v
        if idem:
            headers["Idempotency-Key"] = idem
        r = self.session().request(method, API + path, data=form(data) if data and method != "GET" else None,
                                   params=form(data) if data and method == "GET" else None, headers=headers, timeout=60)
        self.requests += 1
        if v and v == self.pin:
            self.warnings += version_warnings(r.headers, pinned=self.pin, version_header="stripe-version")
        try:
            body = r.json()
        except ValueError:
            body = None
        return r.status_code, r.headers, body

    def ok(self, method, path, data=None, **kw):
        st, h, body = self.req(method, path, data, **kw)
        if st != 200:
            raise RuntimeError(f"{method} {path}: {st} {json.dumps(body)[:200]}")
        return body


def sh(*args, input=None):
    r = subprocess.run([*COMPOSE, *args], capture_output=True, text=True, input=input)
    if r.returncode:  # docker may need the docker group
        r = subprocess.run(["sg", "docker", "-c", shlex.join(COMPOSE + list(args))], capture_output=True, text=True, input=input)
    if r.returncode:
        raise SystemExit(f"{' '.join(args[:4])}...: {r.stderr.strip()[-400:]}")
    return r.stdout


def docker(*args):
    r = subprocess.run(["docker", *args], capture_output=True, text=True)
    if r.returncode:
        r = subprocess.run(["sg", "docker", "-c", shlex.join(["docker", *args])], capture_output=True, text=True)
    return r.stdout.strip()


def run_drills(dsn):
    key = secret("STRIPE_SECRET_KEY")
    if not key.startswith("sk_test_"):
        raise SystemExit("not a test-mode key (sk_test_): refusing to run against live Stripe")
    run = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    tag = {"optum_run": run, "optum_drill": "kept"}
    t0 = int(time.time()) - 5
    probe = Api(key, None)
    st, h, _ = probe.req("GET", "/customers", {"limit": 1}, version=None)
    current = h.get("Stripe-Version")
    api = Api(key, current)
    outside = Api(key, current, outside=True)
    p = Platform(dsn, "stripe-kept-drill")
    out, made = {}, {"customers": [], "products": [], "prices": [], "invoiceitems": [], "payment_intents": []}
    mine = set()

    def customer(name, **extra):
        c = api.ok("POST", "/customers", {"name": name, "email": f"{name.lower().replace(' ', '.')}.{run.lower()}@example.com",
                                          "metadata": tag, **extra})
        made["customers"].append(c["id"])
        mine.add(c["id"])
        return c

    # ---- events: Stripe's changed-since source (the objects have no updated time; the event feed is it)
    def list_events(since_epoch):
        after = None
        while True:
            body = api.ok("GET", "/events", {"limit": 100, "created": {"gte": since_epoch}, **({"starting_after": after} if after else {})})
            for e in body["data"]:
                yield e
            if not body["has_more"]:
                return
            after = body["data"][-1]["id"]

    def is_mine(e):
        o = e["data"]["object"]
        return o.get("id") in mine or (o.get("metadata") or {}).get("optum_run") == run

    def fetch_events(since):
        since_epoch = int(datetime.datetime.fromisoformat(since.replace("Z", "+00:00")).timestamp())
        for e in sorted(list_events(since_epoch), key=lambda e: e["created"]):
            if is_mine(e):
                yield e["id"], iso(e["created"]), e

    def visible(pairs, timeout=40):
        """Events lag a moment: wait until every expected (type, object id) is in the feed."""
        end = time.time() + timeout
        while time.time() < end:
            have = {(e["type"], e["data"]["object"].get("id")) for e in list_events(t0)}
            if set(pairs) <= have:
                return True
            time.sleep(1.5)
        return False

    try:
        k = Kept(p, "stripe", "stripe-kept-drill", echo_slack=5)

        # ---- idempotent: one write, sent three times
        idem = f"kept-drill-{run}-cus"
        email = f"idem.{run.lower()}@example.com"
        body = {"name": "Idempotency drill", "email": email, "metadata": tag}
        sends = [api.req("POST", "/customers", body, idem=idem) for _ in range(3)]
        ids = [b["id"] for _, _, b in sends]
        made["customers"] += list({*ids})
        mine.update(ids)
        replayed = [h.get("Idempotent-Replayed") for _, h, _ in sends]
        listed = api.ok("GET", "/customers", {"email": email, "limit": 10})["data"]
        clash = api.req("POST", "/customers", {**body, "name": "other params, same key"}, idem=idem)
        out["idempotent"] = {"statuses": [s for s, _, _ in sends], "ids": len(set(ids)), "replayed_header": replayed,
                             "customers_with_that_email": len(listed), "reused_key_other_params": [clash[0], (clash[2] or {}).get("error", {}).get("type")]}

        # ---- reconcile: changes made while every webhook was dropped
        a, b = customer("Reconcile A"), customer("Reconcile B")
        api.ok("POST", f"/customers/{a['id']}", {"description": "edited while webhooks were down"})
        prod = api.ok("POST", "/products", {"name": "Kept drill widget", "metadata": tag})
        made["products"].append(prod["id"]); mine.add(prod["id"])
        price = api.ok("POST", "/prices", {"product": prod["id"], "unit_amount": 1500, "currency": "usd", "metadata": tag})
        made["prices"].append(price["id"]); mine.add(price["id"])
        expected = {("customer.created", a["id"]), ("customer.created", b["id"]), ("customer.updated", a["id"]),
                    ("product.created", prod["id"]), ("price.created", price["id"])}
        feed_ready = visible(expected)
        handled = {}
        def handle_event(rid, e):
            handled[(e["type"], e["data"]["object"].get("id"))] = handled.get((e["type"], e["data"]["object"].get("id")), 0) + 1
        first = k.reconcile("events", fetch_events, handle_event, start=iso(t0))
        found = expected & set(handled)
        second = k.reconcile("events", fetch_events, handle_event, overlap_seconds=60)
        out["reconcile"] = {"feed_ready": feed_ready, "expected": len(expected), "found_first_pass": len(found), "missing": sorted(map(str, expected - found)),
                            "first": {x: first[x] for x in ("seen", "handled", "echoes")}, "second": {x: second[x] for x in ("seen", "handled", "echoes")},
                            "handled_at_most_twice": all(v <= 2 for v in handled.values())}

        # ---- inbox: the same events delivered again and out of order
        ids_in_feed = [e["id"] for e in list_events(t0) if is_mine(e)]
        first_delivery = [k.inbox(i) for i in ids_in_feed]
        repeats = [k.inbox(i) for i in reversed(ids_in_feed)] + [k.inbox(i) for i in ids_in_feed]
        out["inbox"] = {"events": len(ids_in_feed), "first_delivery_new": sum(first_delivery), "repeats": len(repeats), "repeats_taken_again": sum(repeats)}

        # ---- echo: own write skipped, a change around the recorder handled
        x, y = customer("Echo X"), customer("Echo Y")
        seen_events = set()
        newly = []
        def handle_customer(rid, rec):
            if rec["_event"] not in seen_events:
                seen_events.add(rec["_event"])
                newly.append((rid, rec["_type"], rec["_event"]))
        def fetch_customers(since):
            for rid, at, e in fetch_events(since):
                if e["type"].startswith("customer."):
                    yield e["data"]["object"]["id"], at, {**e["data"]["object"], "_event": e["id"], "_type": e["type"]}
        visible({("customer.created", x["id"]), ("customer.created", y["id"])})
        k.reconcile("customers", fetch_customers, handle_customer, start=iso(t0))  # drain what's already there
        # the service's own writes
        k.wrote("customers", x["id"], {"description": "own write X"}); api.ok("POST", f"/customers/{x['id']}", {"description": "own write X"})
        k.wrote("customers", y["id"], {"description": "own write Y"}); api.ok("POST", f"/customers/{y['id']}", {"description": "own write Y"})
        visible({("customer.updated", x["id"]), ("customer.updated", y["id"])})
        del newly[:]
        r1 = k.reconcile("customers", fetch_customers, handle_customer)
        own_skipped = not any(r in (x["id"], y["id"]) for r, _, _ in newly)
        # a change around the recorder, to the written field, right after
        outside.ok("POST", f"/customers/{x['id']}", {"description": "edited in the dashboard"})
        visible({("customer.updated", x["id"])})
        del newly[:]
        r2 = k.reconcile("customers", fetch_customers, handle_customer)
        same_field = [r for r, _, _ in newly if r == x["id"]]
        # a change to ANOTHER field, after the echo slack: the written field still matches the mark
        time.sleep(7)
        outside.ok("POST", f"/customers/{y['id']}", {"name": "Echo Y renamed in the dashboard"})
        time.sleep(2)
        del newly[:]
        r3 = k.reconcile("customers", fetch_customers, handle_customer)
        other_field = [r for r, _, _ in newly if r == y["id"]]
        out["echo"] = {"own_writes_skipped": own_skipped, "echoes_first_pass": r1["echoes"], "outside_same_field_handled": len(same_field) == 1,
                       "outside_other_field_after_slack_handled": len(other_field) == 1}

        # ---- limits: a burst past 25 requests a second
        raw429 = []
        def burst_raw(_):
            s, h, _b = api.req("GET", "/customers", {"limit": 1})
            if s == 429:
                raw429.append({k2: v for k2, v in h.items() if k2.lower() in ("retry-after", "x-ratelimit-remaining", "x-ratelimit-reset")})
            return s
        t = time.time()
        with concurrent.futures.ThreadPoolExecutor(60) as ex:
            raw = list(ex.map(burst_raw, range(240)))
        raw_secs = time.time() - t
        statuses = {}
        sleeps = []
        def burst_backoff(_):
            def fn():
                s, h, b = api.req("GET", "/customers", {"limit": 1})
                statuses[s] = statuses.get(s, 0) + 1
                return s, h, b
            try:
                s, _h, _b, waited = call_with_backoff(fn, attempts=10, base=0.5, ceiling=10, sleep=lambda d: (sleeps.append(d), time.sleep(d))[1])
                return s
            except RateLimited:
                return "gave up"
        t = time.time()
        with concurrent.futures.ThreadPoolExecutor(60) as ex:
            kept = list(ex.map(burst_backoff, range(240)))
        out["limits"] = {"raw_requests": len(raw), "raw_429": raw.count(429), "raw_seconds": round(raw_secs, 1), "429_headers_sample": raw429[:1],
                         "backoff_requests": 240, "backoff_final_ok": kept.count(200), "backoff_gave_up": kept.count("gave up"),
                         "backoff_429_absorbed": statuses.get(429, 0), "backoff_sleeps": len(sleeps),
                         "backoff_seconds": round(time.time() - t, 1)}

        # ---- version: a contract recorded under an old pin, checked against the current version
        pi_old = api.ok("POST", "/payment_intents", {"amount": 1000, "currency": "usd", "payment_method_types": ["card"], "metadata": tag}, version=OLD_VERSION)
        made["payment_intents"].append(pi_old["id"])
        c_inv = customer("Version drill")
        ii_old = api.ok("POST", "/invoiceitems", {"customer": c_inv["id"], "price": price["id"], "metadata": tag}, version=OLD_VERSION)
        made["invoiceitems"].append(ii_old["id"])
        contract_pi = {f: _shape(v) for f, v in pi_old.items()}
        contract_ii = {f: _shape(v) for f, v in ii_old.items()}
        st_pi, h_pi, now_pi = api.req("GET", f"/payment_intents/{pi_old['id']}", version=None)  # the account's default (current)
        st_ii, h_ii, now_ii = api.req("GET", f"/invoiceitems/{ii_old['id']}", version=None)
        diff_pi, diff_ii = contract_diff(contract_pi, now_pi), contract_diff(contract_ii, now_ii)
        warn_old_pin = version_warnings(h_pi, pinned=OLD_VERSION, version_header="stripe-version")
        pinned_pi = api.req("GET", f"/payment_intents/{pi_old['id']}", version=OLD_VERSION)
        warn_pinned = version_warnings(pinned_pi[1], pinned=OLD_VERSION, version_header="stripe-version")
        same_again = contract_diff(contract_pi, pinned_pi[2])
        old_param_now = api.req("POST", "/invoiceitems", {"customer": c_inv["id"], "price": price["id"], "metadata": tag})
        if old_param_now[0] == 200:
            made["invoiceitems"].append(old_param_now[2]["id"])
        pm_now = api.req("POST", "/payment_intents", {"amount": 1000, "currency": "usd", "payment_method_types": ["card"], "metadata": tag})
        if pm_now[0] == 200:
            made["payment_intents"].append(pm_now[2]["id"])
        bad_pin = api.req("GET", "/customers", {"limit": 1}, version="2099-01-01")
        out["version"] = {"current": current, "old_pin": OLD_VERSION, "payment_intent_diff": diff_pi, "invoiceitem_diff": diff_ii,
                          "warning_when_old_pin_not_answered": warn_old_pin, "warning_when_pinned_and_answered": warn_pinned,
                          "old_pin_contract_still_holds_when_pinned": same_again == [], "old_param_price_on_current_status": old_param_now[0],
                          "payment_method_types_on_old_pin": 200, "payment_method_types_on_current": [pm_now[0], ((pm_now[2] or {}).get("error") or {}).get("message", "")[:60]],
                          "invalid_pin_status": bad_pin[0], "drill_requests": api.requests, "unexpected_version_warnings": len(api.warnings)}

        # ---- saga: payment, refund, then a step that fails
        def pay(cid, pm="pm_card_visa"):
            return api.req("POST", "/payment_intents", {"amount": 2500, "currency": "usd", "customer": cid, "payment_method": pm, "confirm": True,
                                                       "automatic_payment_methods": {"enabled": True, "allow_redirects": "never"}, "metadata": tag})
        def refunded(pid):
            return api.ok("GET", f"/payment_intents/{pid}", {"expand": ["latest_charge"]})["latest_charge"]["amount_refunded"]
        def audit(name):
            with p.connect() as conn:
                row = conn.execute("select detail from platform_audit where action = 'kept_saga_compensated' and subject = %s order by seq desc limit 1", (name,)).fetchone()
            return row[0] if row else None
        # A: customer, payment, a second payment that's declined: refunded and deleted
        s = {}
        def charge():
            st_, _h, b_ = pay(s["cus"]["id"])
            made["payment_intents"].append(b_["id"]); mine.add(b_["id"]); s["pi"] = b_
        def declined():
            st_, _h, b_ = pay(s["cus"]["id"], "pm_card_chargeDeclined")
            if st_ != 200:
                raise RuntimeError(f"Stripe said {st_}: {b_['error'].get('code')}")
        raised = False
        try:
            with k.saga("saga A: customer, payment, a declined second payment") as saga:
                saga.step(lambda: s.setdefault("cus", customer("Saga A customer")), undo=lambda: api.req("DELETE", f"/customers/{s['cus']['id']}"), label="create customer")
                saga.step(charge, undo=lambda: api.ok("POST", "/refunds", {"payment_intent": s["pi"]["id"]}), label="charge 25.00")
                saga.step(declined, undo=lambda: None, label="second payment")
        except RuntimeError:
            raised = True
        cus_after = api.ok("GET", f"/customers/{s['cus']['id']}")
        out["saga_a"] = {"raised": raised, "refunded_cents": refunded(s["pi"]["id"]), "charged_cents": 2500, "customer_deleted": bool(cus_after.get("deleted")),
                         "audit": audit("saga A: customer, payment, a declined second payment")}
        # B: payment, refund, a failing step: the refund can't be undone; that's audited for a person
        s2 = {}
        def charge2():
            st_, _h, b_ = pay(c_inv["id"])
            made["payment_intents"].append(b_["id"]); mine.add(b_["id"]); s2["pi"] = b_
        def refund2():
            s2["re"] = api.ok("POST", "/refunds", {"payment_intent": s2["pi"]["id"]})
        def cant_unrefund():
            raise RuntimeError("a refund can't be taken back")
        def failing():
            st_, _h, b_ = api.req("POST", "/invoices", {"customer": "cus_does_not_exist"})
            if st_ != 200:
                raise RuntimeError(f"Stripe said {st_}: {b_['error'].get('code')}")
        raised2 = False
        try:
            with k.saga("saga B: payment, refund, a step that fails") as saga:
                saga.step(charge2, undo=lambda: None if refunded(s2["pi"]["id"]) else api.ok("POST", "/refunds", {"payment_intent": s2["pi"]["id"]}), label="charge 25.00")
                saga.step(refund2, undo=cant_unrefund, label="refund")
                saga.step(failing, undo=lambda: None, label="a step that fails")
        except RuntimeError:
            raised2 = True
        out["saga_b"] = {"raised": raised2, "refunded_cents": refunded(s2["pi"]["id"]), "audit": audit("saga B: payment, refund, a step that fails")}
        out["run"] = run
    finally:
        for cid in made["customers"]:
            api.req("DELETE", f"/customers/{cid}")
        for ii in made["invoiceitems"]:
            api.req("DELETE", f"/invoiceitems/{ii}")
        for pid in made["payment_intents"]:
            api.req("POST", f"/payment_intents/{pid}/cancel")  # fails harmlessly on the paid ones
        for pr in made["prices"]:
            api.req("POST", f"/prices/{pr}", {"active": False})
        for pd in made["products"]:
            api.req("POST", f"/products/{pd}", {"active": False})
    return out


def judge(out):
    i, r, n, e, l, v, a, b = (out[x] for x in ("idempotent", "reconcile", "inbox", "echo", "limits", "version", "saga_a", "saga_b"))
    res = {}
    res["idempotent"] = (i["statuses"] == [200] * 3 and i["ids"] == 1 and i["customers_with_that_email"] == 1 and i["replayed_header"][1:] == ["true", "true"]
                         and i["reused_key_other_params"][0] == 400,
                         f"3 sends, one key: {i['ids']} customer made, {i['customers_with_that_email']} listed by its email, replayed header {i['replayed_header'][1:]}; "
                         f"the key reused with other parameters: {i['reused_key_other_params']}")
    res["inbox"] = (n["first_delivery_new"] == n["events"] and n["repeats_taken_again"] == 0,
                    f"{n['events']} events: {n['first_delivery_new']} stored on first delivery; {n['repeats']} repeats (reversed, then in order), {n['repeats_taken_again']} taken again")
    res["reconcile"] = (r["found_first_pass"] == r["expected"] and r["handled_at_most_twice"] and not r["missing"],
                        f"{r['expected']} changes made with webhooks dropped, {r['found_first_pass']} found (missing {r['missing']}); pass 1 saw {r['first']['seen']}, pass 2 saw "
                        f"{r['second']['seen']} (overlap), each handled at most twice")
    res["echo"] = (e["own_writes_skipped"] and e["echoes_first_pass"] >= 2 and e["outside_same_field_handled"] and e["outside_other_field_after_slack_handled"],
                   f"own writes skipped as echoes: {e['own_writes_skipped']} ({e['echoes_first_pass']} echoes); a change around the recorder to the written field handled: "
                   f"{e['outside_same_field_handled']}; to another field after the slack handled: {e['outside_other_field_after_slack_handled']}")
    provoked = l["raw_429"] > 0
    res["limits"] = (l["backoff_final_ok"] == l["backoff_requests"] and l["backoff_gave_up"] == 0 and provoked,
                     f"burst of {l['raw_requests']} in {l['raw_seconds']} s raw: {l['raw_429']} were 429 (headers {l['429_headers_sample']}); through call_with_backoff "
                     f"{l['backoff_final_ok']} of {l['backoff_requests']} ended 200, {l['backoff_gave_up']} gave up, {l['backoff_429_absorbed']} 429s absorbed over "
                     f"{l['backoff_sleeps']} waits, {l['backoff_seconds']} s" + ("" if provoked else " (NO 429 PROVOKED: unit checks only)"))
    res["version"] = ("missing: invoice" in v["payment_intent_diff"] and "missing: price" in v["invoiceitem_diff"] and v["payment_method_types_on_current"][0] == 400
                      and len(v["warning_when_old_pin_not_answered"]) == 1 and v["warning_when_pinned_and_answered"] == []
                      and v["old_pin_contract_still_holds_when_pinned"] and v["unexpected_version_warnings"] == 0 and v["invalid_pin_status"] == 400,
                      f"pin {v['old_pin']} vs current {v['current']}: payment intent {v['payment_intent_diff']}; invoice item {v['invoiceitem_diff']}; version_warnings: "
                      f"{v['warning_when_old_pin_not_answered']} (none when pinned and answered: {v['warning_when_pinned_and_answered']}); the old `price` parameter on the current "
                      f"version: {v['old_param_price_on_current_status']}; `payment_method_types` on a payment intent: accepted on the old pin, on current {v['payment_method_types_on_current']}; an invalid pin: {v['invalid_pin_status']} (not a silent fallback); "
                      f"{v['drill_requests']} pinned drill requests, {v['unexpected_version_warnings']} version warnings")
    res["saga"] = (a["raised"] and a["refunded_cents"] == a["charged_cents"] and a["customer_deleted"] and a["audit"] is not None
                   and b["raised"] and b["refunded_cents"] == 2500 and b["audit"] is not None and len(b["audit"]["after"]["undo_failed"]) == 1,
                   f"A: failure raised {a['raised']}, charged {a['charged_cents']} refunded {a['refunded_cents']}, customer deleted {a['customer_deleted']}, "
                   f"audited undone {a['audit'] and a['audit']['after']['undone']}; B: refunded once ({b['refunded_cents']} cents), undo failed for a person: "
                   f"{b['audit'] and b['audit']['after']['undo_failed']}, undone {b['audit'] and b['audit']['after']['undone']}")
    return res


def main():
    try:
        import psycopg  # noqa: F401
    except ImportError:
        raise SystemExit('psycopg is missing: python3 -m venv /tmp/v && /tmp/v/bin/pip install "psycopg[binary]" requests, then run with /tmp/v/bin/python')
    sh("exec", "-T", "owned-db", "psql", "-U", "owned", "-d", "owned", "-c", f"drop database if exists {DB}")
    sh("exec", "-T", "owned-db", "psql", "-U", "owned", "-d", "owned", "-c", f"create database {DB}")
    ip = docker("inspect", "-f", "{{range .NetworkSettings.Networks}}{{.IPAddress}}{{end}}", "testco-owned-db-1")
    try:
        out = run_drills(f"postgresql://owned:ownedTestPassword00@{ip}:5432/{DB}")
    finally:
        sh("exec", "-T", "owned-db", "psql", "-U", "owned", "-d", "owned", "-c", f"drop database if exists {DB}")
    results = judge(out)
    print(f"run {out.get('run')}, Stripe test mode, API version {out['version']['current']}")
    for name, (ok, detail) in results.items():
        print(f"{'ok  ' if ok else 'FAIL'}  {name:10}  {detail}")
    sys.exit(0 if all(ok for ok, _ in results.values()) else 1)


if __name__ == "__main__":
    main()
