#!/usr/bin/env python3
"""GraphQL as clients really send it (the Workshop limits audit, W9 and W10): the operation a request
names (operationName) out of a document holding several; a batch (an array of operations, answered by
an array); a persisted query (a hash, no text: named by its operationName, its fields from the answer,
whether it writes guessed from its name and said to be); a refusal with no path (the whole request
refused) counted against the request's fields; and a query sent by GET, in the URL.

    check_graphql_more.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731


def rec(t, method, path, body, resp, query=None):
    return {"recording_version": "0.1", "tool": "store", "started": f"2026-11-20T10:00:{t:02d}.000Z", "duration_ms": 5, "method": method,
            "path": path, "query": query or {}, "request": {"headers": {}, "body": body},
            "response": {"status": 200, "headers": {}, "body": resp}, "client": "app"}


rs = [
    rec(1, "POST", "/graphql", {"operationName": "CloseOrder",
                                "query": "query GetOrder { order(id: 1) { id } } mutation CloseOrder { orderClose(id: 1) { order { id status } } }"},
        {"data": {"orderClose": {"order": {"id": "gid://shop/Order/1", "status": "CLOSED"}}}}),
    rec(2, "POST", "/graphql", [{"query": "query { products { id } }"}, {"query": "mutation { productCreate(input: {}) { product { id } } }"}],
        [{"data": {"products": [{"id": "gid://shop/Product/3"}]}}, {"data": {"productCreate": {"product": {"id": "gid://shop/Product/9"}}}}]),
    rec(3, "POST", "/graphql", {"operationName": "CreateCustomer", "variables": {"email": "x@example.com"},
                                "extensions": {"persistedQuery": {"version": 1, "sha256Hash": "5f1c0de0aa"}}},
        {"data": {"customerCreate": {"customer": {"id": "gid://shop/Customer/5"}}}}),
    rec(4, "POST", "/graphql", {"operationName": "GetCustomers", "extensions": {"persistedQuery": {"version": 1, "sha256Hash": "9a9a9a9a9a"}}},
        {"data": {"customers": [{"id": "gid://shop/Customer/5"}]}}),
    rec(5, "POST", "/graphql", {"query": "mutation { orderClose(id: 2) { order { id } } }"},
        {"data": None, "errors": [{"message": "unauthenticated", "extensions": {"code": "UNAUTHENTICATED"}}]}),
    rec(6, "GET", "/graphql", None, {"data": {"shop": {"name": "S"}}}, {"query": "{ shop { name } }"}),
]
with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, "rec"))
    open(os.path.join(d, "rec", "store.jsonl"), "w").write("".join(json.dumps(r) + "\n" for r in rs))
    subprocess.run([OPTUM, "infer", os.path.join(d, "rec"), "-o", os.path.join(d, "out"), "-q"], check=True)
    ops = json.load(open(os.path.join(d, "out", "store.spec.json")))["operations"]
    check("query order" not in ops and "mutation orderClose" in ops, f"the named operation only (CloseOrder, not GetOrder): {sorted(ops)}")
    check(ops.get("mutation orderClose", {}).get("calls") == 2, "orderClose: two calls (one named, one refused)")
    check(ops.get("mutation orderClose", {}).get("errors") == {"UNAUTHENTICATED": 1}, f"a refusal with no path counts: {ops.get('mutation orderClose', {}).get('errors')}")
    check("query products" in ops and "mutation productCreate" in ops, f"both operations of a batch: {sorted(ops)}")
    check(ops.get("mutation productCreate", {}).get("resource") == "Product", "the batch's answers read in order")
    pc, pq = ops.get("mutation customerCreate", {}), ops.get("query customers", {})
    check("persisted" in pc.get("endpoint", "") and pc.get("resource") == "Customer", f"a persisted mutation, by its name and answer: {pc}")
    check("persisted" in pq.get("endpoint", ""), f"a persisted read, apart from the persisted write: {sorted(ops)}")
    check(ops.get("query shop", {}).get("endpoint", "").startswith("GET /graphql"), f"a query sent by GET: {sorted(ops)}")

print("graphql, as sent: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
