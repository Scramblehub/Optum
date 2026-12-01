#!/usr/bin/env python3
"""The Shopify round's second scenario (B), held out from rounds 1 and 2: GraphQL written other ways,
other record types, and a job Shopify runs by itself (docs/plans/saas-plateau.md).

    python3 testco/saas/shopify_scenario_b.py

What it stresses:
  - aliases: two productCreate in one request, under two names (two calls of one operation);
  - several top-level fields in one request (shop and products), and a fragment;
  - other types: a collection, products added to it, a metafield;
  - a bulk operation: Shopify runs it by itself, its status moving CREATED -> RUNNING -> COMPLETED,
    seen by polling it (the company's own reads);
  - a product deleted by the company.
Products only (orders and customers need protected customer data access).
"""
import datetime
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from shopify_scenario import TESTCO, VERSION, Denied, Shopify  # noqa: E402

ACTS_ON = {"mutation productCreate": "Product", "mutation collectionCreate": "Collection", "mutation collectionAddProducts": "Collection",
           "mutation metafieldsSet": "Metafield", "query shop": "Shop", "query products": "Product",
           "mutation bulkOperationRunQuery": "BulkOperation", "query node": "BulkOperation", "mutation productDelete": "Product"}


def main():
    run = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ") + "-b"
    sh = Shopify(run)
    tag = f"optum-run-{run}"
    t0 = time.time()

    two = sh.gql("""mutation two($a: ProductCreateInput!, $b: ProductCreateInput!) {
      first: productCreate(product: $a) { product { id status } userErrors { field message } }
      second: productCreate(product: $b) { product { id status } userErrors { field message } } }""",
                 {"a": {"title": f"Drill gadget A {run}", "status": "ACTIVE", "tags": [tag]},
                  "b": {"title": f"Drill gadget B {run}", "status": "DRAFT", "tags": [tag]}}, "two products, aliased")
    pa, pb = two["first"]["product"]["id"], two["second"]["product"]["id"]
    col = sh.gql("""mutation collectionCreate($input: CollectionInput!) { collectionCreate(input: $input) { collection { id } userErrors { field message } } }""",
                 {"input": {"title": f"Drill collection {run}"}}, "a collection")["collectionCreate"]["collection"]["id"]
    sh.gql("""mutation collectionAddProducts($id: ID!, $productIds: [ID!]!) { collectionAddProducts(id: $id, productIds: $productIds) { collection { id } userErrors { field message } } }""",
           {"id": col, "productIds": [pa, pb]}, "products added to the collection")
    sh.gql("""mutation metafieldsSet($metafields: [MetafieldsSetInput!]!) { metafieldsSet(metafields: $metafields) { metafields { id key } userErrors { field message } } }""",
           {"metafields": [{"ownerId": pa, "namespace": "custom", "key": "care", "type": "single_line_text_field", "value": "hand wash"}]},
           "a metafield on a product")
    sh.gql("""query both($q: String!) { shop { name } products(first: 5, query: $q) { nodes { ...P } } }
              fragment P on Product { id status title }""", {"q": f"tag:{tag}"}, "the shop and the run's products, with a fragment")

    # A bulk operation: Shopify runs it by itself; the company polls its status.
    seen, refused = [], []
    try:
        bulk = sh.gql("""mutation bulkOperationRunQuery($query: String!) { bulkOperationRunQuery(query: $query) { bulkOperation { id status } userErrors { field message } } }""",
                      {"query": '{ products(query: "tag:' + tag + '") { edges { node { id title } } } }'}, "a bulk export of the run's products")
        bid = bulk["bulkOperationRunQuery"]["bulkOperation"]["id"]
        seen = [bulk["bulkOperationRunQuery"]["bulkOperation"]["status"]]
        for _ in range(30):
            st = sh.gql("""query node($id: ID!) { node(id: $id) { ... on BulkOperation { id status objectCount } } }""", {"id": bid},
                        "the bulk export's status")["node"]["status"]
            if st != seen[-1]:
                seen.append(st)
            if st in ("COMPLETED", "FAILED", "CANCELED", "EXPIRED"):
                break
            time.sleep(2)
    except Denied as e:  # bulk operations need a token from Shopify's OAuth install, not a client-credentials one
        refused.append({"what": "bulk operations", "answer": str(e)[:200]})
    sh.gql("""mutation productDelete($input: ProductDeleteInput!) { productDelete(input: $input) { deletedProductId userErrors { field message } } }""",
           {"input": {"id": pb}}, "a product deleted")

    ops = {}
    for c in sh.calls:
        o = ops.setdefault(c["operation"], {"calls": 0, "purposes": set(), "refused": 0})
        o["calls"] += 1
        o["refused"] += 1 if c.get("refused") else 0
        o["purposes"].add(c["purpose"])
    key = {"answer_key_version": "0.2", "tool": "shopify", "run": run, "mode": "development store", "api": "graphql", "scenario": "b",
           "api_version": {"pinned": VERSION, "answered": sorted(v for v in sh.version_answered if v)},
           "window": [datetime.datetime.fromtimestamp(t0, datetime.timezone.utc).isoformat(timespec="seconds"),
                      datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds")],
           "operations": {k: {"calls": v["calls"], "purposes": sorted(v["purposes"]), "resource": ACTS_ON[k], "refused": v["refused"]} for k, v in sorted(ops.items())},
           "statuses": {"Product": ["ACTIVE", "DRAFT"], **({"BulkOperation": sorted(set(seen))} if seen else {})},
           "denied": refused,
           "shopify_by_itself": {"bulk_operation_statuses": seen,
                                 "rule": "the bulk operation's status moves on Shopify's side, seen only by the company's polling"},
           "events": {}}
    out_dir = os.path.join(TESTCO, "data", "saas", "shopify", run)
    os.makedirs(out_dir, exist_ok=True)
    json.dump(key, open(os.path.join(out_dir, "answer_key.json"), "w"), indent=1)

    sh.gql("""mutation productDelete($input: ProductDeleteInput!) { productDelete(input: $input) { deletedProductId userErrors { field message } } }""",
           {"input": {"id": pa}}, harness=True)
    sh.gql("""mutation collectionDelete($input: CollectionDeleteInput!) { collectionDelete(input: $input) { deletedCollectionId userErrors { field message } } }""",
           {"input": {"id": col}}, harness=True)
    print(f"run {run}: {len(sh.calls)} company calls over {len(ops)} operations; bulk statuses {seen}; answer key: {out_dir}/answer_key.json")


if __name__ == "__main__":
    main()
