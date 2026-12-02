#!/usr/bin/env python3
"""optum check-requests: request-side contract checks (docs/notes/saas-profiles/stripe.md, "API drift
found"). The Stripe drills found a request parameter removed (payment_method_types on payment intents)
while the response kept the field: the response check missed it, and it surfaced as a 400 at write
time. Here the requests recorded are checked, offline, against the new version's OpenAPI description:
the removed parameter, a newly required one, an operation gone, a query key no longer taken (also
where the version lists no query parameters at all); an operation whose body takes any field isn't
judged; a field missing from a schema that lists properties but says nothing of others (open by
OpenAPI's default) is reported as not listed without failing; and the same requests pass against the
old version.

    check_request_contract.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731


def rec(t, method, path, body, query=None):
    return {"recording_version": "0.1", "tool": "stripe", "started": f"2026-11-20T10:00:{t:02d}.000Z", "duration_ms": 5, "method": method,
            "path": path, "query": query or {}, "request": {"headers": {}, "body": body},
            "response": {"status": 200, "headers": {}, "body": {"id": f"x_{t}", "object": "thing"}}, "client": "app"}


rs = [rec(1, "POST", "/v1/payment_intents", {"amount": "2500", "currency": "usd", "payment_method_types": ["card"], "metadata": {"order": "7"}}),
      rec(2, "POST", "/v1/payment_intents/pi_1/confirm", {"return_url": "https://shop.example/done"}),
      rec(3, "POST", "/v1/invoiceitems", {"customer": "cus_1", "price": "price_1"}),
      rec(4, "GET", "/v1/customers", None, {"email": "a@example.com", "limit": "3"}),
      rec(5, "POST", "/v1/customers/cus_1", {"metadata": {"k": "v"}, "anything": "x"}),
      rec(6, "POST", "/v1/charges", {"amount": "100", "currency": "usd", "source": "tok_1"}),
      rec(7, "GET", "/v1/balance", None, {"expand": "x"}),
      rec(8, "POST", "/v1/refunds", {"charge": "ch_1", "reason": "duplicate"})]

form = "application/x-www-form-urlencoded"


def body(props, required=(), extra=False):
    # extra: True takes any field; False closes the schema (as Stripe's do); None says nothing.
    s = {"type": "object", "properties": {p: {"type": "string"} for p in props}}
    if required:
        s["required"] = list(required)
    if extra is not None:
        s["additionalProperties"] = extra
    return {"content": {form: {"schema": s}}}


def api(version, new):
    paths = {
        "/v1/payment_intents": {"post": {"requestBody": {"$ref": "#/components/requestBodies/pi"}}},
        "/v1/payment_intents/{intent}/confirm": {"parameters": [{"name": "intent", "in": "path", "required": True}],
                                                 "post": {"requestBody": body(["return_url", "mandate"] + (["payment_method"] if new else []),
                                                                              ["payment_method"] if new else [])}},
        "/v1/invoiceitems": {"post": {"requestBody": body(["customer", "pricing"] if new else ["customer", "price"])}},
        "/v1/customers": {"get": {"parameters": [{"name": "limit", "in": "query"}] + ([] if new else [{"name": "email", "in": "query"}])}},
        "/v1/customers/{customer}": {"post": {"requestBody": body(["metadata"], extra=True)}},
        "/v1/balance": {"get": {"parameters": [] if new else [{"name": "expand", "in": "query"}]}},
        "/v1/refunds": {"post": {"requestBody": body(["charge"] if new else ["charge", "reason"], extra=None if new else False)}},
    }
    if not new:
        paths["/v1/charges"] = {"post": {"requestBody": body(["amount", "currency", "source"])}}
    pi = ["amount", "currency", "metadata"] + ([] if new else ["payment_method_types"])
    return {"openapi": "3.0.0", "info": {"version": version}, "paths": paths,
            "components": {"requestBodies": {"pi": {"content": {form: {"schema": {"$ref": "#/components/schemas/pi_params"}}}}},
                           "schemas": {"pi_params": {"allOf": [{"type": "object", "properties": {p: {} for p in pi}, "required": ["amount"],
                                                              "additionalProperties": False}]}}}}


with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, "rec"))
    open(os.path.join(d, "rec", "stripe.jsonl"), "w").writelines(json.dumps(r) + "\n" for r in rs)
    subprocess.run([OPTUM, "infer", os.path.join(d, "rec"), "-o", os.path.join(d, "out"), "-q"], check=True)
    spec = os.path.join(d, "out", "stripe.spec.json")
    for v, new in (("2024-06-20", False), ("2026-11-18", True)):
        json.dump(api(v, new), open(os.path.join(d, v + ".json"), "w"))

    r = subprocess.run([OPTUM, "check-requests", spec, "--openapi", os.path.join(d, "2024-06-20.json"), "-f", "json"], capture_output=True, text=True)
    old = json.loads(r.stdout or "{}")
    check(r.returncode == 0 and old.get("passed") is True, f"the requests pass against the version they were made for: {r.stdout[-600:]} {r.stderr[-300:]}")

    r = subprocess.run([OPTUM, "check-requests", spec, "--openapi", os.path.join(d, "2026-11-18.json"), "-f", "json"], capture_output=True, text=True)
    check(r.returncode == 1, f"the new version fails: exit {r.returncode} {r.stderr[-300:]}")
    rep = json.loads(r.stdout or "{}")
    ops = {o["operation"]: o for o in rep.get("operations", [])}
    pi = ops.get("POST /v1/payment_intents", {})
    check(pi.get("not_accepted") == ["payment_method_types"], f"the removed parameter (through $ref and allOf): {pi}")
    conf = next((o for k, o in ops.items() if k.startswith("POST /v1/payment_intents/") and k.endswith("/confirm")), {})
    check(conf.get("newly_required") == ["payment_method"], f"a newly required parameter: {conf}")
    ii = ops.get("POST /v1/invoiceitems", {})
    check(ii.get("not_accepted") == ["price"], f"invoice items take pricing now, not price: {ii}")
    check(ops.get("POST /v1/charges", {}).get("status") == "gone", f"an operation gone: {ops.get('POST /v1/charges')}")
    cu = ops.get("GET /v1/customers", {})
    check(cu.get("not_accepted") == ["email (query)"], f"a query key no longer taken: {cu}")
    check(ops.get("GET /v1/balance", {}).get("not_accepted") == ["expand (query)"], f"a query key, the version listing none: {ops.get('GET /v1/balance')}")
    rf = ops.get("POST /v1/refunds", {})
    check(rf.get("not_listed") == ["reason"] and rf.get("not_accepted") == [] and rf.get("status", "").startswith("ok (fields not listed"),
          f"an unlisted field in a schema open by default: reported, not failed: {rf}")
    upd = next((o for k, o in ops.items() if k.startswith("POST /v1/customers/")), {})
    check(upd.get("status", "").startswith("ok (body takes any field"), f"a body taking any field isn't judged: {upd}")

    md = subprocess.run([OPTUM, "check-requests", spec, "--openapi", os.path.join(d, "2026-11-18.json")], capture_output=True, text=True).stdout
    check("**failed**" in md and "`payment_method_types`" in md, "the report names the parameter")

    r = subprocess.run([OPTUM, "check-requests", spec, "--openapi", spec], capture_output=True, text=True)
    check(r.returncode != 0 and "isn't OpenAPI" in r.stderr, f"a description that isn't OpenAPI is refused: {r.stderr[-200:]}")

print("request contract: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
