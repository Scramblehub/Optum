#!/usr/bin/env python3
"""optum generate for more kinds of system (the Workshop limits audit, #3): a GraphQL API (its refusals
inside an HTTP 200 raise, not pass for success) and a SOAP service (called by operation, its fields
in the envelope's Body: the envelope infer reads back as the same operation and fields). A gRPC
system is refused, saying why. The generated service runs with stand-in clients and the calls are
checked; the store's two clients are checked against stand-in servers.

    check_generate_kinds.py OPTUM_BINARY"""
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import types

OPTUM = sys.argv[1]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
run = lambda *a: subprocess.run([OPTUM, *a], capture_output=True, text=True)  # noqa: E731

QUERY = "mutation Mirror($t: Float) { orderMirror(total: $t) { id } }"
plan = {"target": "py:sync", "case": "shop orders", "cases": 3, "preconditions": [], "questions": [], "lifecycle": ["pending", "processing"],
        "steps": [
            {"n": 1, "system": "shopql", "operation": "POST /graphql", "label": "mirror the order", "access": "write",
             "fields": [{"path": "body.query", "source": {"kind": "constant", "value": QUERY}, "support": "3 of 3 orders"},
                        {"path": "body.variables.t", "source": {"kind": "copy", "from": "order.total"}, "support": "3 of 3 orders"}]},
            {"n": 2, "system": "erp", "operation": "POST /OrderService (SOAP CreateOrder)", "label": "create the order in the ERP", "access": "write",
             "fields": [{"path": "body.Customer", "source": {"kind": "copy", "from": "order.customer"}, "support": "3 of 3 orders"},
                        {"path": "body.Total", "source": {"kind": "copy", "from": "order.total"}, "support": "3 of 3 orders"}]}]}
answers = {"target": "py:sync", "service": "sync-generated",
           "systems": {"shop": {"kind": "rest", "url_env": "SHOP_URL", "url_default": "http://shop"},
                       "shopql": {"kind": "graphql", "url_env": "SHOPQL_URL", "url_default": "http://shopql"},
                       "erp": {"kind": "soap", "url_env": "ERP_URL", "url_default": "http://erp", "namespace": "urn:orders"}},
           "case_read": {"system": "shop", "path": "/orders/{}", "why": "the order by id"},
           "answers": {"trigger": {"event": {"path": "/events", "type": "order.paid", "case_id": "order_id", "key": "id"}, "why": "on payment"}}}

with tempfile.TemporaryDirectory() as d:
    pf, af, bench = os.path.join(d, "plan.json"), os.path.join(d, "answers.json"), os.path.join(d, "bench.jsonl")
    json.dump(plan, open(pf, "w"))
    json.dump(answers, open(af, "w"))
    run("audit", "init-test-bench", bench)
    h = run("generate", "--plan", pf, "--hash").stdout.strip()
    run("audit", "approve-test", bench, "--stage", "plan:py:sync", "--step", h, "--reason", "test")
    gen = lambda a, out: run("generate", "--plan", pf, "--answers", a, "--audit", bench, "--store", os.path.join(ROOT, "Core", "store"),  # noqa: E731
                             "-o", out, "--test-bench")
    r = gen(af, os.path.join(d, "out"))
    check(r.returncode == 0, f"generates: {r.stderr[-400:]}")
    grpc = json.loads(json.dumps(answers))
    grpc["systems"]["erp"]["kind"] = "grpc"
    ga = os.path.join(d, "grpc.json")
    json.dump(grpc, open(ga, "w"))
    r2 = gen(ga, os.path.join(d, "out2"))
    check(r2.returncode != 0 and ".proto" in r2.stderr, f"a gRPC system is refused, saying why: {r2.stderr[-200:]}")

    if r.returncode == 0:
        src = open(os.path.join(d, "out", "service.py")).read()
        check("def graphql_json(" in src and "def soap_xml(" in src, "the store's GraphQL and SOAP clients are copied in")
        platform = types.ModuleType("optum_platform")
        platform.ClaimLost = type("ClaimLost", (Exception,), {})
        platform.Platform = type("Platform", (), {"__init__": lambda self, *a, **k: None, "migrate": lambda self: 1})
        sys.modules["optum_platform"] = platform
        sys.modules.setdefault("requests", types.ModuleType("requests"))
        os.environ.update({"SERVICE_DSN": "x", "MODE": "live"})
        spec = importlib.util.spec_from_file_location("generated_kinds", os.path.join(d, "out", "service.py"))
        svc = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(svc)
        calls = []
        svc.rest_json = lambda method, url, **k: (calls.append(("rest", method, url)), {"id": 1, "total": 42.5, "customer": "C-7"})[1]
        svc.graphql_json = lambda url, body, **k: (calls.append(("graphql", url, body)), {"data": {"orderMirror": {"id": "g1"}}})[1]
        svc.soap_xml = lambda url, op, fields, **k: (calls.append(("soap", url, op, fields, k.get("namespace"))), {"OrderId": "SO-9"})[1]
        svc.run(1, {})
        check(calls[0] == ("rest", "GET", "http://shop/orders/1"), f"the order read by id: {calls[:1]}")
        check(("graphql", "http://shopql/graphql", {"query": QUERY, "variables": {"t": 42.5}}) in calls, f"the GraphQL call: {calls}")
        check(("soap", "http://erp/OrderService", "CreateOrder", {"Customer": "C-7", "Total": 42.5}, "urn:orders") in calls, f"the SOAP call: {calls}")

    # The store's clients, against stand-in servers.
    sys.path.insert(0, os.path.join(ROOT, "Core", "store", "python", "graphql_json"))
    sent = {}

    class Resp:
        def __init__(self, body, raw=None):
            self._b, self.content = body, raw if raw is not None else json.dumps(body).encode()

        def raise_for_status(self):
            pass

        def json(self):
            return self._b

    fake = types.ModuleType("requests")
    fake.post = lambda url, **k: (sent.update(k), Resp({"data": None, "errors": [{"message": "not allowed"}]}))[1]
    sys.modules["requests"] = fake
    g = importlib.util.spec_from_file_location("graphql_json_code", os.path.join(ROOT, "Core", "store", "python", "graphql_json", "code.py"))
    gm = importlib.util.module_from_spec(g)
    g.loader.exec_module(gm)
    try:
        gm.graphql_json("http://x/graphql", {"query": "{ a }"})
        check(False, "a GraphQL refusal inside a 200 raises")
    except gm.GraphQLRefused as e:
        check("not allowed" in str(e), "the refusal's message is kept")
    answer = (b'<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body>'
              b'<o:CreateOrderResponse xmlns:o="urn:orders"><o:OrderId>SO-9</o:OrderId><o:Total>42.5</o:Total></o:CreateOrderResponse></s:Body></s:Envelope>')
    fake.post = lambda url, **k: (sent.update(k), Resp(None, answer))[1]
    s = importlib.util.spec_from_file_location("soap_xml_code", os.path.join(ROOT, "Core", "store", "python", "soap_xml", "code.py"))
    sm = importlib.util.module_from_spec(s)
    s.loader.exec_module(sm)
    got = sm.soap_xml("http://erp/OrderService", "CreateOrder", {"Customer": "C-7", "Lines": [{"Sku": "A"}, {"Sku": "B"}]}, namespace="urn:orders")
    check(got == {"OrderId": "SO-9", "Total": 42.5}, f"the answer read back: {got}")
    envelope = sent.get("data", b"").decode()
    # What the client sent, read by infer: the same operation and fields.
    os.makedirs(os.path.join(d, "rec"))
    rec = {"recording_version": "0.1", "tool": "erp", "started": "2026-11-20T10:00:00.000Z", "duration_ms": 5, "method": "POST", "path": "/OrderService",
           "query": {}, "request": {"headers": {"content-type": "text/xml"}, "body": envelope},
           "response": {"status": 200, "headers": {}, "body": answer.decode()}, "client": "svc"}
    open(os.path.join(d, "rec", "erp.jsonl"), "w").write(json.dumps(rec) + "\n")
    run("infer", os.path.join(d, "rec"), "-o", os.path.join(d, "spec"), "-q")
    op = json.load(open(os.path.join(d, "spec", "erp.spec.json")))["operations"].get("soap CreateOrder", {})
    check({"Customer", "Lines", "Lines[].Sku"} <= set(op.get("request_fields", {})), f"infer reads the client's envelope as the same operation: {op}")

print("generate, more kinds: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
