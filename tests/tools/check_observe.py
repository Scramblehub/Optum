#!/usr/bin/env python3
"""The recording proxy's records (testco/observe/record.py): secrets redacted, everything else
kept readable (the behaviour spec is learned from it), HAR import in the same format."""
import base64, json, os, sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "testco", "observe"))
from record import (REDACTED, Pseudonymiser, body_value, client_label, har_to_records, is_secret_key,  # noqa: E402
                    make_record, redact_headers)

# Headers: credentials go, the rest stays.
h = redact_headers({"Authorization": "Bearer sk_live_x", "Cookie": "s=1", "Content-Type": "application/json"})
assert h == {"authorization": REDACTED, "cookie": REDACTED, "content-type": "application/json"}, h

# Keys: whole words, so look-alikes stay readable.
for k in ["password", "api_key", "apiKey", "access_token", "client_secret", "X-Auth", "cvc", "ssn", "tin"]:
    assert is_secret_key(k), k
for k in ["destination", "passenger", "setting", "routing", "number", "invoice_number", "tokenizer_name", "pinned"]:
    assert not is_secret_key(k), k
assert is_secret_key("number", card_context=True) and is_secret_key("card[number]")

# JSON bodies: nested secrets, card numbers in a card only.
v, _ = body_value(json.dumps({"email": "a@b.c", "password": "p", "invoice": {"number": "INV-7"},
                              "card": {"number": "4242424242424242", "exp_month": 12, "cvc": "123"},
                              "items": [{"api_key": "k", "sku": "S1"}]}).encode(), "application/json")
assert v == {"email": "[personal]", "password": REDACTED, "invoice": {"number": "INV-7"},
             "card": {"number": REDACTED, "exp_month": 12, "cvc": REDACTED},
             "items": [{"api_key": REDACTED, "sku": "S1"}]}, v

# Form bodies (Stripe's style).
v, _ = body_value(b"email=a%40b.c&card[number]=4242&amount=500", "application/x-www-form-urlencoded")
assert v == {"email": "[personal]", "card[number]": REDACTED, "amount": "500"}, v

# Odoo's JSON-RPC: the password is an argument, not a key.
rpc = {"jsonrpc": "2.0", "method": "call", "params": {"service": "object", "method": "execute_kw",
       "args": ["testco", 2, "hunter2", "res.partner", "read", [[7]]]}}
v, _ = body_value(json.dumps(rpc).encode(), "application/json", tool="accounting")
assert v["params"]["args"] == ["testco", 2, REDACTED, "res.partner", "read", [[7]]], v
v, _ = body_value(json.dumps(rpc).encode(), "application/json", tool="payments")  # the rule is Odoo's only
assert v["params"]["args"][2] == "hunter2"

# Binary and oversized bodies.
v, cut = body_value(b"\xff\xfe\x00", "application/octet-stream")
assert v == {"base64": base64.b64encode(b"\xff\xfe\x00").decode()} and not cut
v, cut = body_value(b"x" * (300 * 1024), "text/plain")
assert cut and len(v) == 256 * 1024

# A full record: secrets in query strings too.
r = make_record("crm", "2026-11-19T20:00:00Z", 3.14159, "GET", "/api/contacts", {"api_key": "k", "q": "smith"},
                {"Accept": "application/json"}, None, None, 200, {"Set-Cookie": "s=2"}, b'{"total": 1}', "application/json")
assert r["query"] == {"api_key": REDACTED, "q": "smith"} and r["response"]["headers"]["set-cookie"] == REDACTED
assert r["response"]["body"] == {"total": 1} and r["duration_ms"] == 3.14 and r["recording_version"] == "0.1"

# HAR: the named hosts only, same format and redaction.
har = {"log": {"entries": [
    {"startedDateTime": "2026-11-19T20:00:00Z", "time": 5,
     "request": {"method": "POST", "url": "http://127.0.0.1:8069/jsonrpc?debug=1",
                 "headers": [{"name": "Cookie", "value": "session_id=abc"}],
                 "postData": {"mimeType": "application/json", "text": json.dumps(rpc)}},
     "response": {"status": 200, "headers": [], "content": {"mimeType": "application/json", "text": '{"result": []}'}}},
    {"startedDateTime": "2026-11-19T20:00:01Z", "time": 2,
     "request": {"method": "GET", "url": "https://fonts.example.net/x.woff2", "headers": []},
     "response": {"status": 200, "headers": [], "content": {"mimeType": "font/woff2", "text": "AAEC", "encoding": "base64"}}}]}}
recs = har_to_records(har, lambda host: "accounting" if host == "127.0.0.1" else None)
assert len(recs) == 1 and recs[0]["tool"] == "accounting" and recs[0]["query"] == {"debug": "1"}
assert recs[0]["request"]["headers"]["cookie"] == REDACTED and recs[0]["request"]["body"]["params"]["args"][2] == REDACTED
# Credentials under a vendor's own header names (NocoDB's xc-token, xc-auth), by the field rule.
h = redact_headers({"xc-token": "9xjk", "xc-auth": "eyJ", "X-Session-Id": "s1", "ETag": "W/1", "X-Requested-With": "XHR"})
assert h == {"xc-token": REDACTED, "xc-auth": REDACTED, "x-session-id": REDACTED, "etag": "W/1",
             "x-requested-with": "XHR"}, h
# An endpoint that issues a key answers it as bare text (Grist's /api/profile/apiKey): redacted whole;
# an object there goes through the field rule (NocoDB's /api/v1/tokens answers {"token": ...}).
r = make_record("sheets", "2026-01-01T00:00:00Z", 1, "POST", "/api/profile/apiKey", {}, {}, b"{}", "application/json",
                200, {}, b'"bc646240f2ea645802e8"', "application/json")
assert r["response"]["body"] == REDACTED, r["response"]
r = make_record("forms", "2026-01-01T00:00:00Z", 1, "POST", "/api/v1/tokens", {}, {}, b'{"description": "x"}',
                "application/json", 200, {}, b'{"id": 1, "token": "9xjk", "description": "x"}', "application/json")
assert r["response"]["body"] == {"id": 1, "token": REDACTED, "description": "x"}, r["response"]
assert r["request"]["body"] == {"description": "x"}
print("observe: secrets redacted, the rest readable; HAR import in the same format")

# Personal data: keyed tokens, stable, email-shaped; fail closed without a key.
from record import WITHHELD, Pseudonymiser, is_personal_key  # noqa: E402
from record import egress_tool  # noqa: E402
assert egress_tool("api.stripe.com", "api.stripe.com=stripe, api.hubapi.com=hubspot") == "stripe"
assert egress_tool("API.Stripe.com", "api.stripe.com=stripe") == "stripe"
assert egress_tool("files.stripe.com", "api.stripe.com=stripe") is None  # default-deny: not listed, not recorded
assert egress_tool("api.stripe.com", "") is None
P = Pseudonymiser(b"k" * 32)
for k in ["email", "receipt_email", "billing_email", "phone", "first_name", "lastName", "address_1", "postcode",
          "postal_code", "street", "username", "login", "user_login", "displayName"]:
    assert is_personal_key(k), k
for k in ["status", "total", "sku", "address_type", "company", "ref", "currency", "name", "last_login", "login_count"]:
    assert not is_personal_key(k), k
t1, t2 = P.token("Jane@Example.com", email=True), P.token(" jane@example.com", email=True)
assert t1 == t2 and t1.startswith("pii_") and t1.endswith("@pseudonym.invalid"), (t1, t2)
assert Pseudonymiser(b"j" * 32).token("jane@example.com", email=True) != t1  # another key, other tokens
order = {"billing": {"first_name": "Jane", "last_name": "Doe", "email": "jane@example.com", "phone": "07700 900123",
                     "address_1": "12 High St", "city": "Leeds", "postcode": "LS1 1AA", "country": "GB"},
         "line_items": [{"name": "Mug", "quantity": 2}], "status": "pending", "total": "18.00",
         "customer_note": "please email jane@example.com first"}
out = P.apply(order)
b = out["billing"]
assert b["email"] == t1 and b["first_name"].startswith("pii_") and b["address_1"].startswith("pii_"), b
assert b["city"] == "Leeds" and b["country"] == "GB", b  # city and country kept: coarse, and useful
assert out["line_items"][0]["name"] == "Mug" and out["status"] == "pending", out  # a product's name stays
assert out["customer_note"] == f"please email {t1} first", out["customer_note"]
partner = P.apply({"name": "Jane Doe", "email": "jane@example.com"})  # a name beside an email: a person
assert partner["name"].startswith("pii_") and partner["email"] == t1, partner
assert "jane" not in json.dumps(out).lower() and "high st" not in json.dumps(out).lower()
assert Pseudonymiser(None).apply(order)["billing"]["email"] == WITHHELD  # no key: withheld, not recorded
v, _ = body_value(b"receipt_email=jane%40example.com&amount=500", "application/x-www-form-urlencoded", pseudo=P)
assert v == {"receipt_email": t1, "amount": "500"}, v
r = make_record("shop", "2026-11-21T10:00:00Z", 1, "GET", "/customers", {"email": "jane@example.com"}, {}, None,
                None, 200, {}, json.dumps([{"id": 7, "email": "Jane@example.com"}]).encode(), "application/json", P)
assert r["query"]["email"] == t1 and r["response"]["body"][0]["email"] == t1 and r["response"]["body"][0]["id"] == 7, r
assert r["personal"] == f"pseudonymised:{P.key_id}" and make_record(
    "shop", "t", 1, "GET", "/", {}, {}, None, None, 200, {}, None, None)["personal"] == "withheld"
print("observe: personal data pseudonymised (stable, keyed, email-shaped), withheld without a key")

# Callers: a compose service keeps its name; a machine's own name (a person's laptop) never appears.
p = Pseudonymiser(b"k" * 32)
assert client_label("testco-automation-1", p) == "automation"
assert client_label("testco-generated-orders-1", p) == "generated-orders"
mine = client_label("JanesLaptop", p)
assert mine.startswith("machine-") and "jane" not in mine.lower(), mine
assert client_label("janeslaptop", p) == mine and client_label("OtherDesk", p) != mine, "stable per machine, distinct across"
assert client_label("172.18.0.1", p).startswith("machine-")
assert client_label("JanesLaptop") == "machine", "no key: no token either"
print("client labels ok")

