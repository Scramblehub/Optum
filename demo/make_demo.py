#!/usr/bin/env python3
"""The demo company: a week of a fictional homeware shop's traffic, made up end to end and seeded,
so Optum's outputs (the builder's suite first) can be opened, built on and tested without the test
company, Docker, or anyone's real recordings.

    python3 demo/make_demo.py                         # demo/recordings/ and demo/model.json
    python3 demo/make_demo.py --optum build/release/Core/optum   # ...and the suite, demo/suite/
    python3 demo/make_demo.py --out DIR --optum BIN   # all of it somewhere else (the test compares)

Every record goes through the recorder's own make_record (testco/observe/record.py), so secrets are
redacted and personal values pseudonymised exactly as on live traffic, with a demo key that is in
this file on purpose: there is nobody real behind any of it.

The week has what a real one has, so every part of the suite has something to show:
  - orders that are paid, packed and completed, some refunded, some put on hold and released;
  - cards declined (Stripe's 402, then its charge.failed event: the order fails);
  - orders cancelled by staff, and orders the shop refuses (a product that doesn't exist: 400);
  - lookups of orders that don't exist (404), a CRM contact that already exists (409);
  - staff tools, the storefront, a warehouse app, a nightly sync, Stripe's webhook, and one
    person's own machine (a keyed token, as the recorder labels any caller that isn't a service);
  - in the model: flows that never ran in the week, one of them seasonal.
"""
import argparse
import datetime
import json
import os
import random
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "testco", "observe"))
from record import Pseudonymiser, make_record  # noqa: E402

DEMO_KEY = b"optum-demo-company-key-not-a-secret"
PSEUDO = Pseudonymiser(DEMO_KEY)
START = datetime.datetime(2026, 11, 2, 8, 0, tzinfo=datetime.timezone.utc)
SHOP = "/wp-json/wc/v3"
FIRST = ["Ada", "Ben", "Cleo", "Dev", "Esme", "Finn", "Gita", "Hal", "Iris", "Jon", "Kai", "Lena", "Milo", "Nia", "Owen"]
LAST = ["Abbott", "Byrne", "Carver", "Dunn", "Ellis", "Frost", "Grant", "Hayes", "Irwin", "Jules", "Kerr", "Lowe"]
PRODUCTS = [("Oak serving board", "24.00"), ("Linen napkins (set of 4)", "18.50"), ("Stoneware mug", "12.00"),
            ("Copper kettle", "64.00"), ("Wool throw", "89.00"), ("Glass carafe", "22.00"), ("Cast-iron pan", "48.00"),
            ("Beeswax candles (pair)", "9.50"), ("Rattan basket", "34.00"), ("Enamel colander", "27.00"),
            ("Ceramic planter", "19.00"), ("Walnut spoon set", "16.00")]


class Week:
    def __init__(self, seed):
        self.rng = random.Random(seed)
        self.t = START
        self.lines = {}  # tool -> records
        # Someone's own machine, labelled the way the recorder labels any caller that isn't a service:
        # a keyed token, never its name.
        self.machine = "machine-" + PSEUDO.token("jamieslaptop")[4:12]

    def tick(self, lo=1, hi=9):
        self.t += datetime.timedelta(minutes=self.rng.randint(lo, hi), seconds=self.rng.randint(0, 59))

    def call(self, tool, client, method, path, status, body=None, response=None, query=None):
        self.tick(0, 2)
        started = self.t.strftime("%Y-%m-%dT%H:%M:%S.") + f"{self.rng.randint(0, 999):03d}Z"
        enc = (lambda v: None if v is None else json.dumps(v).encode())
        rec = make_record(tool, started, self.rng.uniform(8, 240), method, path, query or {},
                          {"host": f"{tool}.democo.internal", "authorization": "Bearer demo", "user-agent": client,
                           "content-type": "application/json"},
                          enc(body), "application/json" if body is not None else None, status,
                          {"content-type": "application/json"}, enc(response), "application/json" if response is not None else None,
                          PSEUDO)
        rec["client"] = client
        self.lines.setdefault(tool, []).append(rec)
        return response

    def rpc(self, client, model, method, args, result):
        body = {"jsonrpc": "2.0", "method": "call", "params": {"service": "object", "method": "execute_kw",
                                                                 "args": ["democo", 2, "demo-password", model, method, args]}}
        self.call("accounting", client, "POST", "/jsonrpc", 200, body, {"jsonrpc": "2.0", "id": None, "result": result})
        return result


def person(rng, i):
    first, last = rng.choice(FIRST), rng.choice(LAST)
    return {"first_name": first, "last_name": last, "email": f"{first}.{last}{i}@example.com".lower(),
            "phone": f"07700 900{rng.randint(100, 999)}", "address_1": f"{rng.randint(1, 120)} {rng.choice(['Mill', 'Quay', 'Elm', 'Kiln'])} Street",
            "city": rng.choice(["Leeds", "Bristol", "York", "Bath", "Hull"]), "postcode": f"LS{rng.randint(1, 28)} {rng.randint(1, 9)}AB",
            "country": "GB"}


def build(seed):
    w = Week(seed)
    rng = w.rng
    products = [{"id": 100 + i, "name": n, "sku": f"DC-{100 + i}", "price": p, "regular_price": p, "status": "publish",
                 "stock_status": "instock" if rng.random() > 0.15 else "outofstock", "stock_quantity": rng.randint(0, 60),
                 "categories": [{"id": 1 + i % 3, "name": ["Kitchen", "Table", "Living"][i % 3]}]} for i, (n, p) in enumerate(PRODUCTS)]
    customers = []
    for i in range(30):
        p = person(rng, i)
        customers.append({"id": 500 + i, "email": p["email"], "first_name": p["first_name"], "last_name": p["last_name"],
                          "date_created": (START - datetime.timedelta(days=rng.randint(5, 400))).strftime("%Y-%m-%dT%H:%M:%S"),
                          "billing": {k: p[k] for k in ("first_name", "last_name", "email", "phone", "address_1", "city", "postcode", "country")},
                          "orders_count": 0, "is_paying_customer": True})
    contacts = {}
    orders, next_id = {}, 4001

    def order_view(o):
        return {k: o[k] for k in ("id", "status", "currency", "total", "customer_id", "date_created", "date_modified",
                                  "payment_method", "transaction_id", "billing", "line_items", "customer_note")}

    def set_status(client, o, status, extra=None):
        o["status"] = status
        o["date_modified"] = w.t.strftime("%Y-%m-%dT%H:%M:%S")
        o.update(extra or {})
        w.call("shop", client, "PUT", f"{SHOP}/orders/{o['id']}", 200, {"status": status, **(extra or {})}, order_view(o))

    for day in range(7):
        w.t = START + datetime.timedelta(days=day)
        # Morning: the storefront refreshes its catalogue, staff look at what's waiting.
        w.call("shop", "storefront", "GET", f"{SHOP}/products", 200, None, products, {"per_page": "50"})
        waiting = [order_view(o) for o in orders.values() if o["status"] == "processing"]
        w.call("shop", "staff-portal", "GET", f"{SHOP}/orders", 200, None, waiting, {"status": "processing", "per_page": "100"})
        for _ in range(rng.randint(9, 14)):
            w.tick(4, 40)
            c = rng.choice(customers)
            if rng.random() < 0.06:  # a product that no longer exists: the shop refuses the order
                w.call("shop", "storefront", "POST", f"{SHOP}/orders", 400,
                       {"customer_id": c["id"], "line_items": [{"product_id": 999, "quantity": 1}]},
                       {"code": "woocommerce_rest_invalid_product_id", "message": "Invalid product ID.", "data": {"status": 400}})
                continue
            items = []
            for p in rng.sample([p for p in products if p["stock_status"] == "instock"], rng.randint(1, 3)):
                q = rng.randint(1, 3)
                items.append({"product_id": p["id"], "name": p["name"], "sku": p["sku"], "quantity": q,
                              "price": float(p["price"]), "total": f"{float(p['price']) * q:.2f}"})
            o = {"id": next_id, "status": "pending", "currency": "GBP", "customer_id": c["id"],
                 "total": f"{sum(float(i['total']) for i in items) + 4.95:.2f}", "date_created": w.t.strftime("%Y-%m-%dT%H:%M:%S"),
                 "date_modified": w.t.strftime("%Y-%m-%dT%H:%M:%S"), "payment_method": "stripe", "transaction_id": "",
                 "billing": dict(c["billing"]), "line_items": items, "customer_note": rng.choice(["", "", "Gift wrap please", "Leave with neighbour"])}
            next_id += 1
            orders[o["id"]] = o
            w.call("shop", "storefront", "POST", f"{SHOP}/orders", 201,
                   {"customer_id": c["id"], "status": "pending", "billing": o["billing"],
                    "line_items": [{"product_id": i["product_id"], "quantity": i["quantity"]} for i in items]}, order_view(o))
            cents = round(float(o["total"]) * 100)
            if day == 6 and rng.random() < 0.2:  # the week ends with the customer still at the payment page
                continue
            fate = rng.random()
            if fate < 0.08:  # staff cancel it (the customer phoned) before it's paid
                w.tick()
                set_status("staff-portal", o, "cancelled")
                continue
            charge = {"amount": cents, "currency": "gbp", "source": "tok_visa", "receipt_email": c["email"],
                      "metadata": {"order_id": str(o["id"])}}
            if fate < 0.18:  # the card is declined
                w.call("payments", "storefront", "POST", "/v1/charges", 402, charge,
                       {"error": {"type": "card_error", "code": "card_declined", "decline_code": "insufficient_funds",
                                  "message": "Your card was declined.", "charge": f"ch_dc{o['id']}"}})
                w.call("hooks", "stripe", "POST", "/stripe-events", 200,
                       {"type": "charge.failed", "data": {"object": {"id": f"ch_dc{o['id']}", "amount": cents, "failure_code": "card_declined",
                                                                     "metadata": {"order_id": str(o["id"])}}}}, {"received": True})
                set_status("payments-webhook", o, "failed")
                continue
            ch = w.call("payments", "storefront", "POST", "/v1/charges", 200, charge,
                        {"id": f"ch_{o['id']}x{rng.randint(1000, 9999)}", "object": "charge", "amount": cents, "currency": "gbp",
                         "status": "succeeded", "paid": True, "captured": True, "receipt_email": c["email"],
                         "metadata": {"order_id": str(o["id"])}, "outcome": {"type": "authorized", "risk_level": "normal"}})
            w.call("hooks", "stripe", "POST", "/stripe-events", 200,
                   {"type": "charge.succeeded", "data": {"object": {"id": ch["id"], "amount": cents, "metadata": {"order_id": str(o["id"])}}}},
                   {"received": True})
            set_status("payments-webhook", o, "processing", {"transaction_id": ch["id"]})
            if rng.random() < 0.07:  # an address to check: on hold, then released
                w.tick()
                set_status("staff-portal", o, "on-hold")
                w.tick()
                set_status("staff-portal", o, "processing")
        # Afternoon: the warehouse packs what's paid; staff and one person's laptop look things up.
        w.t = START + datetime.timedelta(days=day, hours=9)
        for o in [o for o in orders.values() if o["status"] == "processing"]:
            if day == 6 and rng.random() < 0.5:  # the week ends before the warehouse gets to it
                continue
            w.tick(1, 6)
            w.call("shop", "warehouse-app", "GET", f"{SHOP}/orders/{o['id']}", 200, None, order_view(o))
            set_status("warehouse-app", o, "completed")
        for client in ("staff-portal", w.machine):
            for _ in range(rng.randint(2, 4)):
                o = rng.choice(list(orders.values()))
                w.call("shop", client, "GET", f"{SHOP}/orders/{o['id']}", 200, None, order_view(o))
        w.call("shop", "staff-portal", "GET", f"{SHOP}/orders/{next_id + 50}", 404, None,
               {"code": "woocommerce_rest_shop_order_invalid_id", "message": "Invalid ID.", "data": {"status": 404}})
        done = [o for o in orders.values() if o["status"] == "completed" and not o.get("refund_checked")]
        for o in done:
            o["refund_checked"] = True
            if rng.random() < 0.06:  # returned: staff refund it
                w.tick()
                set_status("staff-portal", o, "refunded")
        w.call("shop", "staff-portal", "GET", f"{SHOP}/customers", 200, None, customers[:20], {"per_page": "20"})
        w.call("crm", "staff-portal", "GET", "/api/v1/Contact", 200, None,
               {"total": len(contacts), "list": list(contacts.values())[:20]}, {"maxSize": "20"})
        # Night: the sync invoices the day's completed orders and keeps the CRM's contacts up to date.
        w.t = START + datetime.timedelta(days=day, hours=22)
        for o in [o for o in orders.values() if o["status"] == "completed" and not o.get("invoiced")]:
            o["invoiced"] = True
            c = next(c for c in customers if c["id"] == o["customer_id"])
            partner = w.rpc("nightly-sync", "res.partner", "search", [[["email", "=", c["email"]]]], [7000 + c["id"] - 500])
            move = w.rpc("nightly-sync", "account.move", "create",
                         [{"move_type": "out_invoice", "partner_id": partner[0], "ref": f"order {o['id']}",
                           "invoice_line_ids": [[0, 0, {"name": i["name"], "quantity": i["quantity"], "price_unit": i["price"]}]
                                                for i in o["line_items"]]}], 9000 + o["id"])
            w.rpc("nightly-sync", "account.move", "action_post", [[move]], True)
            if c["id"] not in contacts:
                contact = {"id": f"6{c['id']}", "firstName": c["first_name"], "lastName": c["last_name"], "emailAddress": c["email"],
                           "phoneNumber": c["billing"]["phone"], "addressCity": c["billing"]["city"], "accountName": None,
                           "createdAt": w.t.strftime("%Y-%m-%d %H:%M:%S"), "description": "From the shop"}
                w.call("crm", "nightly-sync", "POST", "/api/v1/Contact", 200,
                       {k: contact[k] for k in ("firstName", "lastName", "emailAddress", "phoneNumber", "addressCity", "description")}, contact)
                contacts[c["id"]] = contact
            elif rng.random() < 0.3:  # the sync forgets it made this one: the CRM says so
                w.call("crm", "nightly-sync", "POST", "/api/v1/Contact", 409,
                       {"firstName": c["first_name"], "lastName": c["last_name"], "emailAddress": c["email"]},
                       {"reason": "Duplicate", "data": {"emailAddress": c["email"]}})
    return w


MODEL_NOTE = ("A hand-written stand-in for `optum model -f json` over the demo company (there is no demo code "
              "to analyse): only the parts the builder's suite reads.")


def model():
    never = "never ran in the recorded window, and nothing in the code depends on it"
    return {"model_version": "0.1", "source": "demo company (made up: demo/make_demo.py)", "note": MODEL_NOTE,
            "window": [START.strftime("%Y-%m-%d"), (START + datetime.timedelta(days=6)).strftime("%Y-%m-%d")],
            "systems": ["shop", "payments", "accounting", "crm", "hooks"], "capabilities": [], "workflows": {},
            "components": [
                {"id": "n8n:abandoned-basket-email", "replaceability": {"class": "unknown", "reason": never, "confidence": "low"}},
                {"id": "cron:christmas-gift-cards", "replaceability": {"class": "unknown", "confidence": "low",
                 "reason": "never ran in the recorded window: scheduled for December only (seasonal), so a week in November can't show it"}},
                {"id": "py:nightly_sync.invoice_completed", "replaceability": {"class": "essential", "confidence": "high",
                 "reason": "invoices every completed order: accounting depends on it"}}]}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", type=int, default=2026)
    ap.add_argument("--out", default=HERE, help="where recordings/, model.json and suite/ go (default: demo/)")
    ap.add_argument("--optum", help="an optum binary: also generate the suite with it")
    a = ap.parse_args()
    w = build(a.seed)
    rec_dir = os.path.join(a.out, "recordings")
    shutil.rmtree(rec_dir, ignore_errors=True)
    os.makedirs(rec_dir)
    for tool, recs in sorted(w.lines.items()):
        with open(os.path.join(rec_dir, f"{tool}.jsonl"), "w", encoding="utf-8") as f:
            f.writelines(json.dumps(r, ensure_ascii=False) + "\n" for r in recs)
    with open(os.path.join(a.out, "model.json"), "w", encoding="utf-8") as f:
        json.dump(model(), f, indent=1)
        f.write("\n")
    print(f"demo company: {sum(len(r) for r in w.lines.values())} recordings over {len(w.lines)} tools -> {rec_dir}")
    if a.optum:
        suite = os.path.join(a.out, "suite")
        shutil.rmtree(suite, ignore_errors=True)
        subprocess.run([a.optum, "suite", "--model", os.path.join(a.out, "model.json"), "--recordings", rec_dir, "-o", suite], check=True)


if __name__ == "__main__":
    main()
