"""Recordings of a tool's traffic, for learning its behaviour from outside (docs/plans/phase3.md,
"Learning a tool we can't read"). Pure functions: no mitmproxy or Docker needed, so they're
tested on their own (tests/tools/check_observe.py) and shared by the proxy addon and HAR import.

A recording is JSON lines, one exchange per line:

    {"recording_version": "0.1", "tool": "accounting", "started": "2026-11-19T20:01:02.123Z",
     "duration_ms": 12.5, "method": "POST", "path": "/jsonrpc", "query": {},
     "request": {"headers": {...}, "body": <JSON, text, or {"base64": ...}>},
     "response": {"status": 200, "headers": {...}, "body": ...}}

Secrets never reach a recording: credential headers, and body fields named like secrets
(password, token, api key, card number, ...) become "[redacted]"; tools whose APIs pass secrets
positionally (Odoo's JSON-RPC: the password is an argument) have their own rule.

Personal data is pseudonymised as it is recorded (docs/plans/access-and-permissions.md): emails,
phone numbers, names, address lines and postcodes become keyed tokens (HMAC-SHA256 under a key
the company holds). The same value always gives the same token, so linking still works (the same
customer in two tools, an order's workflow), but the value can't be read back. Emails stay
email-shaped. Without a key, personal values are withheld ("[personal]"): it fails closed.
"""
import base64
import hashlib
import hmac
import json
import re
import urllib.parse

RECORDING_VERSION = "0.1"
REDACTED = "[redacted]"
MAX_BODY = 256 * 1024  # bigger bodies are cut, with "truncated": true

SECRET_HEADERS = {"authorization", "proxy-authorization", "cookie", "set-cookie", "x-api-key", "api-key",
                  "x-auth-token", "x-n8n-api-key", "stripe-signature", "x-hub-signature", "x-hub-signature-256"}
# Words that make a field a secret. Whole words of the key (split at _, -, [, ], camelCase), so
# "destination" or "passenger" stay readable: over-redacting would hide what the spec must learn.
SECRET_WORDS = {"password", "passwd", "passphrase", "pwd", "secret", "token", "apikey", "authorization", "auth",
                "cvc", "cvv", "ssn", "tin", "itin", "iban", "pin", "otp", "sessionid", "csrf"}
SECRET_PAIRS = {("api", "key"), ("access", "token"), ("refresh", "token"), ("client", "secret"), ("session", "id")}


def key_words(key):
    key = re.sub(r"([a-z0-9])([A-Z])", r"\1_\2", str(key))
    return [w for w in re.split(r"[^A-Za-z0-9]+", key.lower()) if w]


def is_secret_key(key, card_context=False):
    words = key_words(key)
    if any(w in SECRET_WORDS for w in words) or any(p in zip(words, words[1:]) for p in SECRET_PAIRS):
        return True
    # A card number: "number" inside a card, or a form key like card[number].
    return "number" in words and (card_context or "card" in words)


# Words that make a field personal data (whole words of the key, as for secrets).
PERSONAL_WORDS = {"email", "phone", "mobile", "tel", "telephone", "firstname", "lastname", "surname", "fullname",
                  "postcode", "postal", "zip", "zipcode", "street", "dob", "birthdate", "birthday"}
PERSONAL_PAIRS = {("first", "name"), ("last", "name"), ("full", "name"), ("given", "name"), ("family", "name"),
                  ("contact", "name"), ("customer", "name"), ("billing", "name"), ("shipping", "name"),
                  ("address", "1"), ("address", "2"), ("address", "line"), ("street", "address"), ("date", "of")}
PERSON_SIBLINGS = {"email", "phone", "mobile"}  # a "name" next to one of these is a person's name
WITHHELD = "[personal]"
EMAIL = re.compile(r"[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}")


def is_personal_key(key):
    words = key_words(key)
    if any(w in PERSONAL_WORDS for w in words) or any(p in zip(words, words[1:]) for p in PERSONAL_PAIRS):
        return True
    # A login is often made from the person's name (erin.drill): the field alone, or a pair; a
    # last_login is a date, not a login.
    if words in (["username"], ["login"], ["nickname"], ["user", "name"], ["user", "login"], ["login", "name"],
                 ["display", "name"], ["screen", "name"], ["user", "nicename"]):
        return True
    return words == ["address"]  # address_1/address_line are pairs above; address_type isn't personal


class Pseudonymiser:
    """Keyed tokens for personal values. key: bytes held by the company, or None to withhold."""

    def __init__(self, key=None):
        self.key = key
        self.key_id = hmac.new(key, b"optum-key-id", hashlib.sha256).hexdigest()[:8] if key else None

    def token(self, value, email=False):
        if self.key is None:
            return WITHHELD
        norm = str(value).strip()
        norm = norm.lower() if email else " ".join(norm.split())
        h = hmac.new(self.key, norm.encode(), hashlib.sha256).hexdigest()[:16]
        return f"pii_{h}@pseudonym.invalid" if email else f"pii_{h}"

    def field(self, key, value):
        if value is None or value == "" or isinstance(value, bool):
            return value
        email = "email" in key_words(key) or (isinstance(value, str) and EMAIL.fullmatch(value.strip() or "x") is not None)
        return self.token(value, email=email)

    def text(self, value):
        """Emails inside free text ("Receipt for jane@x.com") become tokens; the rest stays."""
        if not isinstance(value, str) or "@" not in value:
            return value
        return EMAIL.sub(lambda m: self.token(m.group(0), email=True), value)

    def apply(self, obj):
        if isinstance(obj, dict):
            person = any(w in PERSON_SIBLINGS for k in obj for w in key_words(k))
            out = {}
            for k, v in obj.items():
                words = key_words(k)
                if isinstance(v, (dict, list)):
                    out[k] = self.apply(v)
                elif is_personal_key(k) or (person and words == ["name"]):
                    out[k] = self.field(k, v) if not isinstance(v, (int, float)) or isinstance(v, bool) else self.field(k, str(v))
                else:
                    out[k] = self.text(v)
            return out
        if isinstance(obj, list):
            return [self.apply(v) for v in obj]
        return self.text(obj)

    def marker(self):
        return f"pseudonymised:{self.key_id}" if self.key else "withheld"


NO_KEY = Pseudonymiser(None)


def client_label(name, pseudo=NO_KEY):
    """Who called, as recorded. A compose service (<project>-<service>-<n>) is a system and keeps its
    service name. Anything else (a machine's host name, a bare address) may be a person's own machine:
    a keyed token, so the same machine is still the same caller across the recordings without
    naming it; "machine" with no key."""
    parts = name.split("-")
    if len(parts) >= 3 and parts[-1].isdigit() and all(parts):
        return "-".join(parts[1:-1])
    token = pseudo.token(name.lower())
    return "machine" if token == WITHHELD else f"machine-{token[4:12]}"


def load_key(path):
    """The pseudonymisation key from a file (raw bytes, or hex text), or None if there is none."""
    try:
        raw = open(path, "rb").read().strip()
    except OSError:
        return None
    try:
        return bytes.fromhex(raw.decode())
    except ValueError:
        return raw or None


def is_secret_header(name):
    """A header carrying a credential: the known ones, or any whose name has a secret word in it, by
    the same rule as fields (NocoDB's xc-token and xc-auth, a vendor's x-session-id)."""
    return name.lower() in SECRET_HEADERS or is_secret_key(name)


def redact_headers(headers):
    return {k.lower(): (REDACTED if is_secret_header(k) else v) for k, v in headers.items()}


def is_secret_path(path):
    """An endpoint that issues or takes credentials (/api/profile/apiKey, /api/v1/tokens, /auth/...):
    a body there that isn't an object (a bare key, a JWT as text) is redacted whole; an object's
    fields go through the field rule as anywhere else."""
    words = key_words(path)
    words += [w[:-1] for w in words if w.endswith("s") and len(w) > 3]
    return any(w in SECRET_WORDS for w in words) or any(p in zip(words, words[1:]) for p in SECRET_PAIRS)


def _redact_value(obj, card_context=False):
    if isinstance(obj, dict):
        out = {}
        for k, v in obj.items():
            in_card = card_context or str(k).lower() in ("card", "payment_method_data", "source")
            if isinstance(v, (dict, list)):
                out[k] = _redact_value(v, in_card)
            elif is_secret_key(k, in_card):
                out[k] = REDACTED
            else:
                out[k] = v
        return out
    if isinstance(obj, list):
        return [_redact_value(v, card_context) for v in obj]
    return obj


def _odoo_jsonrpc(body):
    """Odoo's JSON-RPC passes the password positionally: common.login/authenticate(db, login,
    password, ...), object.execute/execute_kw(db, uid, password, ...)."""
    params = body.get("params") if isinstance(body, dict) else None
    if isinstance(params, dict) and params.get("service") in ("common", "object") and isinstance(params.get("args"), list):
        args = list(params["args"])
        if len(args) > 2 and params.get("method") in ("login", "authenticate", "execute", "execute_kw"):
            args[2] = REDACTED
        body = {**body, "params": {**params, "args": args}}
    return body


TOOL_RULES = {"accounting": _odoo_jsonrpc}


def body_value(raw, content_type, tool=None, pseudo=NO_KEY):
    """A body as stored in a recording: parsed JSON or form data (redacted, personal data
    pseudonymised), text (emails in it pseudonymised), or base64."""
    if raw is None or raw == b"":
        return None, False
    truncated = len(raw) > MAX_BODY
    raw = raw[:MAX_BODY]
    ct = (content_type or "").lower()
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError:
        return {"base64": base64.b64encode(raw).decode()}, truncated
    if "json" in ct or (text[:1] in "{[" and not truncated):
        try:
            value = _redact_value(json.loads(text))
            rule = TOOL_RULES.get(tool)
            return pseudo.apply(rule(value) if rule else value), truncated
        except ValueError:
            pass
    if "x-www-form-urlencoded" in ct:
        pairs = urllib.parse.parse_qsl(text, keep_blank_values=True)
        return pseudo.apply(_redact_value({k: v for k, v in pairs})), truncated
    return pseudo.text(text), truncated


def egress_tool(host, spec):
    """The tool a host is, in egress mode: spec is "api.stripe.com=stripe,api.hubspot.com=hubspot"
    (EGRESS_TOOLS). A host not listed is None: not recorded (default-deny)."""
    for pair in (spec or "").split(","):
        h, _, tool = pair.strip().partition("=")
        if h and tool and host.lower() == h.lower():
            return tool
    return None


def make_record(tool, started, duration_ms, method, path, query, req_headers, req_body, req_ct,
                status, resp_headers, resp_body, resp_ct, pseudo=NO_KEY):
    req_value, req_cut = body_value(req_body, req_ct, tool, pseudo)
    resp_value, resp_cut = body_value(resp_body, resp_ct, tool, pseudo)
    if is_secret_path(path):
        req_value = req_value if isinstance(req_value, (dict, list)) or req_value is None else REDACTED
        resp_value = resp_value if isinstance(resp_value, (dict, list)) or resp_value is None else REDACTED
    query = pseudo.apply({k: (REDACTED if is_secret_key(k) else v) for k, v in query.items()})
    rec = {
        "recording_version": RECORDING_VERSION,
        "tool": tool,
        "started": started,
        "duration_ms": round(duration_ms, 2),
        "method": method,
        "path": path,
        "query": query,
        "request": {"headers": redact_headers(req_headers), "body": req_value},
        "response": {"status": status, "headers": redact_headers(resp_headers), "body": resp_value},
    }
    rec["personal"] = pseudo.marker()
    if req_cut or resp_cut:
        rec["truncated"] = True
    return rec


def har_to_records(har, tool_for_host, pseudo=NO_KEY):
    """A browser recording (HAR) as recording lines. `tool_for_host(host)` names the tool for a
    host, or None to leave the request out (other sites the browser talked to)."""
    out = []
    for e in har.get("log", {}).get("entries", []):
        req, resp = e.get("request", {}), e.get("response", {})
        url = urllib.parse.urlsplit(req.get("url", ""))
        tool = tool_for_host(url.hostname or "")
        if not tool:
            continue
        def headers(lst):
            return {h["name"]: h["value"] for h in lst or []}
        def har_body(text, encoding=None):
            if text is None:
                return None
            return base64.b64decode(text) if encoding == "base64" else text.encode()
        post = req.get("postData") or {}
        content = resp.get("content") or {}
        out.append(make_record(
            tool, e.get("startedDateTime"), float(e.get("time") or 0), req.get("method", "GET"), url.path,
            dict(urllib.parse.parse_qsl(url.query, keep_blank_values=True)), headers(req.get("headers")),
            har_body(post.get("text")), post.get("mimeType"), int(resp.get("status") or 0),
            headers(resp.get("headers")), har_body(content.get("text"), content.get("encoding")),
            content.get("mimeType"), pseudo))
    return out
