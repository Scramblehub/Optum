#!/usr/bin/env python3
"""What each tool offers, from what it publishes about itself: the input to `optum model --contracts`
(how much of each service the company uses: docs/simplicity.md).

    python3 testco/fetch_contracts.py [-o testco/data/contracts] [--tools shop,crm,accounting,payments]

Published descriptions only, as a company could get them for a real SaaS (an OpenAPI file, a route
index, a schema endpoint): never the tool's code. Each is written as one file per tool:

    {"tool", "source", "fetched_at",
     "operations": [{"method", "path"}],            # every operation offered, ids as {}
     "resources": {"<name>": {"fields": [...]}}}    # the kinds of record it offers, with their fields

  shop        WooCommerce's REST route index (GET /wp-json/wc/v3), with each route's arguments
  crm         EspoCRM's metadata: its business record types (scopes) and their fields; its REST API is
              the same five operations for every record type
  accounting  Odoo's models (ir.model, not transient) and their fields (ir.model.fields), through its
              JSON-RPC API; the standard ORM methods on each
  payments    Stripe's published OpenAPI description (github.com/stripe/openapi), which stripe-mock
              implements

Requests carry the harness header, so the recordings leave them out.
"""
import argparse
import base64
import datetime
import json
import os
import re
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
HARNESS = {"X-Optum-Harness": "testco"}
STRIPE_SPEC = "https://raw.githubusercontent.com/stripe/openapi/master/openapi/spec3.json"
ORM_METHODS = ["search", "search_read", "search_count", "read", "create", "write", "unlink", "fields_get", "name_search",
               "read_group"]


def get(url, auth=None, timeout=120):
    h = dict(HARNESS)
    if auth:
        h["Authorization"] = "Basic " + base64.b64encode(f"{auth[0]}:{auth[1]}".encode()).decode()
    with urllib.request.urlopen(urllib.request.Request(url, headers=h), timeout=timeout) as r:
        return json.loads(r.read())


def template(path):
    """A route's parameters as {}: WooCommerce's (?P<id>[\\d]+), OpenAPI's {id}."""
    path = re.sub(r"\(\?P<[^>]+>[^)]*\)", "{}", path)
    return re.sub(r"\{[^}]*\}", "{}", path)


def shop():
    index = get("http://127.0.0.1:8080/wp-json/wc/v3", ("admin", "testcoShopApiPassword00"))
    ops, resources = [], {}
    for route, info in index["routes"].items():
        path = "/wp-json" + template(route)
        segs = [s for s in path.split("/") if s and s != "{}"]
        res = segs[3] if len(segs) > 3 else None  # /wp-json/wc/v3/<resource>/...
        for ep in info.get("endpoints", []):
            for m in ep.get("methods", []):
                ops.append({"method": m, "path": path})
            if res and any(m in ("POST", "PUT") for m in ep.get("methods", [])):
                resources.setdefault(res, {"fields": []})
                for arg in (ep.get("args") or {}):
                    if arg not in ("id", "context", "force") and arg not in resources[res]["fields"]:
                        resources[res]["fields"].append(arg)
        if res:
            resources.setdefault(res, {"fields": []})
    return "WooCommerce REST route index (GET /wp-json/wc/v3)", ops, resources


def crm():
    auth = ("admin", "testcoCrmApiPassword00")
    scopes = get("http://127.0.0.1:8090/api/v1/Metadata?key=scopes", auth)
    kinds = sorted(k for k, v in scopes.items() if isinstance(v, dict) and v.get("entity") and v.get("object"))
    ops, resources = [], {}
    for k in kinds:
        fields = get(f"http://127.0.0.1:8090/api/v1/Metadata?key=entityDefs.{k}.fields", auth) or {}
        resources[k] = {"fields": sorted(fields)}
        for m, p in (("GET", ""), ("POST", ""), ("GET", "/{}"), ("PUT", "/{}"), ("PATCH", "/{}"), ("DELETE", "/{}")):
            ops.append({"method": m, "path": f"/api/v1/{k}{p}"})
    return "EspoCRM metadata (scopes marked as business objects, their entityDefs fields)", ops, resources


def accounting():
    from load import Odoo
    odoo = Odoo()
    models = odoo("ir.model", "search_read", [["transient", "=", False]], fields=["model"])
    fields = odoo("ir.model.fields", "search_read", [["model_id.transient", "=", False]], fields=["model", "name"])
    by_model = {}
    for f in fields:
        by_model.setdefault(f["model"], []).append(f["name"])
    ops, resources = [], {}
    for m in sorted(x["model"] for x in models):
        resources[m] = {"fields": sorted(by_model.get(m, []))}
        for meth in ORM_METHODS:
            ops.append({"method": "rpc", "path": f"rpc {m}.{meth}"})
    return "Odoo's models (ir.model, not transient) and fields (ir.model.fields), over JSON-RPC", ops, resources


def payments():
    spec = get(STRIPE_SPEC, timeout=300)
    ops, resources = [], {}
    for path, item in spec["paths"].items():
        for m in item:
            if m.lower() in ("get", "post", "delete", "put", "patch"):
                ops.append({"method": m.upper(), "path": template(path)})
        segs = [s for s in template(path).split("/") if s and s != "{}"]
        if len(segs) > 1 and segs[0] == "v1":
            res = segs[1]
            resources.setdefault(res, {"fields": []})
            post = item.get("post") or {}
            schema = (((post.get("requestBody") or {}).get("content") or {}).get("application/x-www-form-urlencoded") or {}).get("schema") or {}
            for f in (schema.get("properties") or {}):
                if f not in resources[res]["fields"]:
                    resources[res]["fields"].append(f)
    return f"Stripe's published OpenAPI description ({STRIPE_SPEC})", ops, resources


FETCHERS = {"shop": shop, "crm": crm, "accounting": accounting, "payments": payments}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-o", "--out", default=os.path.join(HERE, "data", "contracts"))
    ap.add_argument("--tools", default=",".join(FETCHERS))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    for tool in a.tools.split(","):
        source, ops, resources = FETCHERS[tool]()
        seen, unique = set(), []
        for o in ops:
            k = (o["method"], o["path"])
            if k not in seen:
                seen.add(k)
                unique.append(o)
        doc = {"tool": tool, "source": source,
               "fetched_at": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
               "operations": unique, "resources": resources}
        json.dump(doc, open(os.path.join(a.out, f"{tool}.json"), "w"), indent=1)
        print(f"{tool:11} {len(unique):5} operations, {len(resources):4} kinds of record  ({source})")


if __name__ == "__main__":
    main()
