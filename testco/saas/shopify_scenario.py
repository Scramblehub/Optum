#!/usr/bin/env python3
"""The Shopify round's scenario, with its answer key (docs/plans/saas-plateau.md): a small shop's use
of Shopify's Admin API (GraphQL), on the development store, on throwaway data, recorded through the
egress recorder.

    python3 testco/saas/shopify_scenario.py     # needs observe-egress up, and SHOPIFY_STORE_DOMAIN,
                                                #   SHOPIFY_CLIENT_ID, SHOPIFY_CLIENT_SECRET in testco/secrets/secrets.env

The Admin API is GraphQL: every operation is a POST to one URL, its meaning in the body (a query or a
mutation, and the fields it asks for). The answer key names each operation the way the company's code
does: "mutation productCreate", "query order".

What the company does: a product with two variants; two customers; an order made and marked paid,
then part-refunded; another order cancelled; tags updated; reads of an order and of orders.
What Shopify does by itself: the events it writes on each order (placed, paid, refunded, cancelled),
read from the order's event history: none of them is a separate call by the company.

The access token comes from the app's client credentials (valid a day, held in memory only); getting
it, and the answer key's own reads, carry the harness header. Everything made is tagged with the run
and deleted at the end (orders cancelled and deleted, the products and customers deleted).
"""
import datetime
import json
import os
import re
import sys
import time

import requests

HERE = os.path.dirname(os.path.abspath(__file__))
TESTCO = os.path.dirname(HERE)
SECRETS = os.path.join(TESTCO, "secrets", "secrets.env")
CA = os.path.join(TESTCO, "secrets", "mitmproxy", "mitmproxy-ca-cert.pem")
PROXY = {"https": "http://127.0.0.1:8888"}
HARNESS = {"X-Optum-Harness": "testco"}
VERSION = "2025-10"
# The truth: the record type each operation acts on, as written by whoever wrote the calls (us).
ACTS_ON = {"mutation productCreate": "Product", "mutation productUpdate": "Product", "mutation productVariantsBulkCreate": "ProductVariant",
           "mutation tagsAdd": "Product", "query product": "Product", "query products": "Product", "mutation customerCreate": "Customer",
           "mutation orderCreate": "Order", "mutation orderMarkAsPaid": "Order", "mutation refundCreate": "Refund",
           "mutation orderCancel": "Order", "query order": "Order", "query orders": "Order"}  # pinned: Shopify answers with its oldest supported version when a pinned one expires


def secret(name):
    for line in open(SECRETS):
        m = re.match(rf'\s*{name}\s*=\s*"?([^"\s]+)', line)
        if m:
            return m.group(1)
    raise SystemExit(f"{name} isn't in {SECRETS}")


def root_fields(query):
    """The operation's type and its top-level fields: 'mutation { productCreate(...) { ... } }' ->
    ('mutation', ['productCreate']). Enough for the answer key; aliases and fragments aren't used."""
    q = re.sub(r"#[^\n]*", "", query).strip()
    kind = "mutation" if q.startswith("mutation") else "query"
    body = q[q.index("{") + 1:]
    fields, depth, i = [], 0, 0
    while i < len(body):
        c = body[i]
        if c in "({":
            depth += 1
        elif c in ")}":
            depth -= 1
            if depth < 0:
                break
        elif depth == 0 and body.startswith("...", i):  # a fragment spread: not a field
            i += 3
            while i < len(body) and (body[i].isalnum() or body[i] in "_ "):
                i += 1
            continue
        elif depth == 0 and (c.isalpha() or c == "_"):
            j = i
            while j < len(body) and (body[j].isalnum() or body[j] == "_"):
                j += 1
            name, k = body[i:j], j
            while k < len(body) and body[k].isspace():
                k += 1
            if k < len(body) and body[k] == ":":  # alias: field
                k += 1
                while k < len(body) and body[k].isspace():
                    k += 1
                j = k
                while j < len(body) and (body[j].isalnum() or body[j] == "_"):
                    j += 1
                name = body[k:j]
            fields.append(name)
            i = j
            continue
        i += 1
    return kind, fields


class Denied(Exception):
    """Shopify refused: a scope, or protected customer data the app isn't approved for."""


class Shopify:
    def __init__(self, run):
        self.shop = secret("SHOPIFY_STORE_DOMAIN")
        self.run = run
        self.s = requests.Session()
        self.s.proxies = PROXY
        self.s.verify = CA
        r = self.s.post(f"https://{self.shop}/admin/oauth/access_token", headers={**HARNESS, "Accept": "application/json"},
                        data={"grant_type": "client_credentials", "client_id": secret("SHOPIFY_CLIENT_ID"),
                              "client_secret": secret("SHOPIFY_CLIENT_SECRET")}, timeout=30)
        r.raise_for_status()
        self.token = r.json()["access_token"]
        self.calls, self.version_answered = [], set()
        self._waits, self.waited = 0, 0.0  # retries on "temporarily unavailable", and the seconds waited

    def gql(self, query, variables=None, purpose="", harness=False):
        headers = {"X-Shopify-Access-Token": self.token, "Content-Type": "application/json", **(HARNESS if harness else {})}
        r = self.s.post(f"https://{self.shop}/admin/api/{VERSION}/graphql.json", json={"query": query, "variables": variables or {}},
                        headers=headers, timeout=60)
        r.raise_for_status()
        out = r.json()
        self.version_answered.add(r.headers.get("X-Shopify-API-Version"))
        if out.get("errors"):
            if any((e.get("extensions") or {}).get("code") == "ACCESS_DENIED" for e in out["errors"]):
                if not harness:
                    kind, fields = root_fields(query)
                    self.calls += [{"operation": f"{kind} {f}", "purpose": purpose, "refused": True} for f in fields]
                raise Denied(json.dumps(out["errors"])[:300])
            raise SystemExit(f"{purpose or 'setup'}: {json.dumps(out['errors'])[:400]}")
        data = out.get("data") or {}
        for f, v in data.items():
            if isinstance(v, dict) and v.get("userErrors"):
                if any("temporarily unavailable" in (e.get("message") or "") for e in v["userErrors"]) and self._waits < 8:
                    # Shopify finishes an order in the background: a mutation right after waits, then tries again.
                    self._waits += 1
                    self.waited += 2 ** self._waits * 0.5
                    time.sleep(2 ** self._waits * 0.5)
                    return self.gql(query, variables, purpose, harness)
                raise SystemExit(f"{purpose}: {f}: {v['userErrors']}")
        self._waits = 0
        if not harness:
            kind, fields = root_fields(query)
            for f in fields:
                self.calls.append({"operation": f"{kind} {f}", "purpose": purpose})
        return data


PRODUCT = """mutation productCreate($product: ProductCreateInput!) { productCreate(product: $product) { product { id status variants(first: 5) { nodes { id } } } userErrors { field message } } }"""
VARIANTS = """mutation productVariantsBulkCreate($productId: ID!, $variants: [ProductVariantsBulkInput!]!) { productVariantsBulkCreate(productId: $productId, variants: $variants, strategy: REMOVE_STANDALONE_VARIANT) { productVariants { id price } userErrors { field message } } }"""
CUSTOMER = """mutation customerCreate($input: CustomerInput!) { customerCreate(input: $input) { customer { id } userErrors { field message } } }"""
ORDER = """mutation orderCreate($order: OrderCreateOrderInput!) { orderCreate(order: $order) { order { id displayFinancialStatus } userErrors { field message } } }"""
PAID = """mutation orderMarkAsPaid($input: OrderMarkAsPaidInput!) { orderMarkAsPaid(input: $input) { order { id displayFinancialStatus } userErrors { field message } } }"""
REFUND = """mutation refundCreate($input: RefundInput!) { refundCreate(input: $input) { refund { id } order { id displayFinancialStatus } userErrors { field message } } }"""
CANCEL = """mutation orderCancel($orderId: ID!) { orderCancel(orderId: $orderId, reason: CUSTOMER, refund: false, restock: true, notifyCustomer: false) { job { id } orderCancelUserErrors { field message } } }"""
TAGS = """mutation tagsAdd($id: ID!, $tags: [String!]!) { tagsAdd(id: $id, tags: $tags) { node { id } userErrors { field message } } }"""
READ_ORDER = """query order($id: ID!) { order(id: $id) { id displayFinancialStatus displayFulfillmentStatus cancelledAt } }"""
READ_ORDERS = """query orders($q: String!) { orders(first: 10, query: $q) { nodes { id displayFinancialStatus } } }"""
EVENTS = """query order($id: ID!) { order(id: $id) { id displayFinancialStatus cancelledAt events(first: 50) { nodes { id createdAt message action appTitle attributeToApp attributeToUser criticalAlert } } } }"""


def main():
    run = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    sh = Shopify(run)
    tag = f"optum-run-{run}"
    t0 = time.time()

    p = sh.gql(PRODUCT, {"product": {"title": f"Drill widget {run}", "status": "ACTIVE", "tags": [tag],
                                     "productOptions": [{"name": "Size", "values": [{"name": "Small"}, {"name": "Large"}]}]}},
               "a product")["productCreate"]["product"]
    sh.gql(VARIANTS, {"productId": p["id"], "variants": [{"optionValues": [{"optionName": "Size", "name": "Small"}], "price": "20.00"},
                                                        {"optionValues": [{"optionName": "Size", "name": "Large"}], "price": "30.00"}]},
           "its variants and prices")
    variants = sh.gql("""query product($id: ID!) { product(id: $id) { variants(first: 5) { nodes { id price } } } }""", {"id": p["id"]},
                      "the product's variants")["product"]["variants"]["nodes"]
    denied = []
    try:
        customers = [sh.gql(CUSTOMER, {"input": {"firstName": "Drill", "lastName": f"Customer {i}", "email": f"shop{i}.{run.lower()}@example.com",
                                                 "tags": [tag]}}, "a customer")["customerCreate"]["customer"]["id"] for i in (1, 2)]
    except Denied as e:  # protected customer data: the app isn't approved for it
        denied.append({"what": "customers (protected customer data)", "answer": str(e)[:200]})
        customers = [None, None]

    def order(customer, variant, qty):
        o = {"lineItems": [{"variantId": variant, "quantity": qty}], "financialStatus": "PENDING", "tags": [tag], "currency": "USD"}
        if customer:
            o["customer"] = {"toAssociate": {"id": customer}}
        return sh.gql(ORDER, {"order": o}, "an order")["orderCreate"]["order"]
    # A product's own lifecycle: drafted, published, archived.
    for st in ("DRAFT", "ACTIVE", "ARCHIVED"):
        sh.gql("""mutation productUpdate($product: ProductUpdateInput!) { productUpdate(product: $product) { product { id status } userErrors { field message } } }""",
               {"product": {"id": p["id"], "status": st}}, f"the product set {st.lower()}")
    sh.gql(TAGS, {"id": p["id"], "tags": ["featured"]}, "the product tagged")
    sh.gql("""query products($q: String!) { products(first: 10, query: $q) { nodes { id status } } }""", {"q": f"tag:{tag}"}, "list the run's products")

    orders = []
    try:
        o1 = order(customers[0], variants[0]["id"], 2)
        orders.append(o1)
        sh.gql(PAID, {"input": {"id": o1["id"]}}, "the order marked paid (paid by bank transfer)")
        lines = sh.gql("""query order($id: ID!) { order(id: $id) { lineItems(first: 5) { nodes { id quantity } } transactions { id kind gateway } } }""",
                       {"id": o1["id"]}, "the order's lines")["order"]
        parent = next((t for t in lines["transactions"] if t["kind"] in ("SALE", "CAPTURE")), None)
        refund = {"orderId": o1["id"], "notify": False, "refundLineItems": [{"lineItemId": lines["lineItems"]["nodes"][0]["id"], "quantity": 1}]}
        if parent:
            refund["transactions"] = [{"orderId": o1["id"], "parentId": parent["id"], "kind": "REFUND", "gateway": parent["gateway"], "amount": "20.00"}]
        sh.gql(REFUND, {"input": refund}, "a partial refund")
        o2 = order(customers[1], variants[1]["id"], 1)
        orders.append(o2)
        sh.gql(CANCEL, {"orderId": o2["id"]}, "the second order cancelled")
        sh.gql(READ_ORDER, {"id": o1["id"]}, "look up an order")
        time.sleep(3)  # the cancellation runs as a job
        sh.gql(READ_ORDERS, {"q": f"tag:{tag}"}, "list the run's orders")
    except Denied as e:
        denied.append({"what": "orders (protected customer data)", "answer": str(e)[:200]})

    # --- the answer key ----------------------------------------------------------------------------
    statuses, events = {}, {"by_company_call": 0, "by_shopify_itself": 0, "messages": []}
    statuses["Product"] = {"DRAFT", "ACTIVE", "ARCHIVED"}
    for o in orders:
        d = sh.gql(EVENTS, {"id": o["id"]}, harness=True)["order"]
        statuses.setdefault("Order", set()).add(d["displayFinancialStatus"])
        for e in d["events"]["nodes"]:
            by_app = e.get("attributeToApp")
            events["by_company_call" if by_app else "by_shopify_itself"] += 1
            events["messages"].append({"action": e.get("action"), "by_app": by_app, "by_user": e.get("attributeToUser")})
    ops = {}
    for c in sh.calls:
        o = ops.setdefault(c["operation"], {"calls": 0, "purposes": set(), "refused": 0})
        o["calls"] += 1
        o["refused"] += 1 if c.get("refused") else 0
        o["purposes"].add(c["purpose"])
    key = {"answer_key_version": "0.2", "tool": "shopify", "run": run, "mode": "development store", "api": "graphql",
           "api_version": {"pinned": VERSION, "answered": sorted(v for v in sh.version_answered if v)},
           "window": [datetime.datetime.fromtimestamp(t0, datetime.timezone.utc).isoformat(timespec="seconds"),
                      datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds")],
           "operations": {k: {"calls": v["calls"], "purposes": sorted(v["purposes"]), "resource": ACTS_ON[k], "refused": v["refused"]}
                          for k, v in sorted(ops.items())},
           "statuses": {k: sorted(v) for k, v in statuses.items()},
           "denied": denied,
           "waited_for_shopify_seconds": sh.waited,
           "events": {"order_events": events,
                      "rule": "an order event attributed to an app was caused by the company's call (our app); the rest Shopify wrote itself"}}
    out_dir = os.path.join(TESTCO, "data", "saas", "shopify", run)
    os.makedirs(out_dir, exist_ok=True)
    json.dump(key, open(os.path.join(out_dir, "answer_key.json"), "w"), indent=1)

    # --- clean up ----------------------------------------------------------------------------------
    for o in orders:
        try:
            sh.gql("""mutation orderDelete($orderId: ID!) { orderDelete(orderId: $orderId) { deletedId userErrors { field message } } }""",
                   {"orderId": o["id"]}, harness=True)
        except SystemExit as e:
            print(f"cleanup: order {o['id']} not deleted: {e}")
    sh.gql("""mutation productDelete($input: ProductDeleteInput!) { productDelete(input: $input) { deletedProductId userErrors { field message } } }""",
           {"input": {"id": p["id"]}}, harness=True)
    for c in [c for c in customers if c]:
        try:
            sh.gql("""mutation customerDelete($input: CustomerDeleteInput!) { customerDelete(input: $input) { deletedCustomerId userErrors { field message } } }""",
                   {"input": {"id": c}}, harness=True)
        except SystemExit as e:
            print(f"cleanup: customer not deleted (it has orders): {str(e)[:120]}")
    print(f"run {run}: {len(sh.calls)} company calls over {len(ops)} operations; order events {events['by_company_call']} by the app, "
          f"{events['by_shopify_itself']} by Shopify; statuses {key['statuses']}; api {key['api_version']}; answer key: {out_dir}/answer_key.json")


if __name__ == "__main__":
    main()
