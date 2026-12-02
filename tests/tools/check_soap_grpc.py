#!/usr/bin/env python3
"""SOAP and gRPC (the Workshop limits audit, W7 and W8): two SOAP operations on one URL are two
operations, each with its fields (from the element in the envelope's Body, and its answer's); a gRPC
call is its service's method, with its message read without the schema (numbered fields: numbers,
strings, nested messages), not a base64 blob reported as a field.

    check_soap_grpc.py OPTUM_BINARY"""
import base64
import json
import os
import struct
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731


def rec(tool, t, path, body, resp, ct):
    return {"recording_version": "0.1", "tool": tool, "started": f"2026-11-20T10:00:{t:02d}.000Z", "duration_ms": 5, "method": "POST",
            "path": path, "query": {}, "request": {"headers": {"content-type": ct}, "body": body},
            "response": {"status": 200, "headers": {"content-type": ct}, "body": resp}, "client": "app"}


def soap(inner):
    return ('<?xml version="1.0"?><soap:Envelope xmlns:soap="http://schemas.xmlsoap.org/soap/envelope/" xmlns:o="urn:orders">'
            f"<soap:Header/><soap:Body>{inner}</soap:Body></soap:Envelope>")


def pb_string(field, s):
    b = s.encode()
    return bytes([field << 3 | 2, len(b)]) + b


def grpc(msg):
    return {"base64": base64.b64encode(b"\x00" + struct.pack(">I", len(msg)) + msg).decode()}


create = soap("<o:CreateOrder><o:Customer>C-7</o:Customer><o:Total>42.50</o:Total><o:Line><o:Sku>A</o:Sku></o:Line><o:Line><o:Sku>B</o:Sku></o:Line></o:CreateOrder>")
created = soap("<o:CreateOrderResponse><o:OrderId>SO-9</o:OrderId><o:Status>open</o:Status></o:CreateOrderResponse>")
get = soap("<o:GetOrder><o:OrderId>SO-9</o:OrderId></o:GetOrder>")
got = soap("<o:GetOrderResponse><o:OrderId>SO-9</o:OrderId><o:Total>42.50</o:Total></o:GetOrderResponse>")
req = pb_string(1, "SO-9") + bytes([2 << 3 | 0, 3]) + bytes([3 << 3 | 2]) + bytes([len(pb_string(1, "sku-A"))]) + pb_string(1, "sku-A")
rsp = pb_string(1, "SO-9") + pb_string(2, "confirmed")
with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, "rec"))
    with open(os.path.join(d, "rec", "erp.jsonl"), "w") as f:
        f.write(json.dumps(rec("erp", 1, "/OrderService", create, created, "text/xml")) + "\n")
        f.write(json.dumps(rec("erp", 2, "/OrderService", get, got, "text/xml")) + "\n")
    with open(os.path.join(d, "rec", "fulfil.jsonl"), "w") as f:
        f.write(json.dumps(rec("fulfil", 3, "/shop.v1.Orders/ConfirmOrder", grpc(req), grpc(rsp), "application/grpc")) + "\n")
    subprocess.run([OPTUM, "infer", os.path.join(d, "rec"), "-o", os.path.join(d, "out"), "-q"], check=True)
    ops = json.load(open(os.path.join(d, "out", "erp.spec.json")))["operations"]
    check(set(ops) == {"soap CreateOrder", "soap GetOrder"}, f"two SOAP operations, not one: {sorted(ops)}")
    c = ops.get("soap CreateOrder", {})
    check(c.get("resource") == "Order", f"its resource from the operation's name: {c.get('resource')}")
    check({"Customer", "Total", "Line", "Line[].Sku"} <= set(c.get("request_fields", {})), f"its fields, from the envelope: {sorted(c.get('request_fields', {}))}")
    check(c.get("request_fields", {}).get("Total") == ["number"], f"a number read as one: {c.get('request_fields', {}).get('Total')}")
    check({"OrderId", "Status"} <= set(c.get("response_fields", {})), f"its answer's fields: {sorted(c.get('response_fields', {}))}")
    g = json.load(open(os.path.join(d, "out", "fulfil.spec.json")))["operations"]
    o = g.get("grpc shop.v1.Orders/ConfirmOrder", {})
    check(bool(o), f"the gRPC method is the operation: {sorted(g)}")
    check("base64" not in o.get("request_fields", {}), f"no base64 blob as a field: {sorted(o.get('request_fields', {}))}")
    check({"#1", "#2", "#3", "#3.#1"} <= set(o.get("request_fields", {})), f"the message's numbered fields, nested too: {sorted(o.get('request_fields', {}))}")
    check(o.get("request_fields", {}).get("#2") == ["number"] and o.get("request_fields", {}).get("#1") == ["string"],
          f"a number and a string: {o.get('request_fields')}")
    check(o.get("resource") == "Order" and "#2" in o.get("response_fields", {}), f"its resource and its answer: {o.get('resource')} {o.get('response_fields')}")

print("soap and grpc: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
