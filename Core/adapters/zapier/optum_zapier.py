#!/usr/bin/env python3
"""Optum frontend adapter for Zapier exports (docs/protocol.md).

Reads a Zapier export (the account's zap export: {"zaps": [...]}, each zap's steps as "nodes" keyed by
id with a parent_id, or as an ordered "steps" list) and describes it as a graph, as the n8n adapter
does:
  - each zap is a `program` node, `zapier:<zap id>`
  - each step is a `step`, `zapier:<zap id>/<step id> <app>.<action>`, defined by its zap
  - a step follows its parent (or the step before it): a `triggers` edge
  - Webhooks by Zapier's requests reach `external` nodes with the ids Optum's code frontends use
    (`http:<host><path>`); its catch-hook is the zap's webhook trigger
  - database steps with a table reach `store` nodes (`sql:<table>`)
  - an app's steps (HubSpot, Google Sheets...) reach `external` nodes `saas:<app>`: a read (a trigger,
    or a search) `reads`, a write `sends_to`; Zapier's own apps (Filter, Formatter, Paths, Delay,
    Code, Storage, Schedule) are logic

The export format is read as Zapier documents and exports it; checked here on exports written to
that shape, not yet on a customer's.

Python 3.8+, standard library only. Run `optum_zapier.py describe` or `optum_zapier.py extract`.
"""
import json
import os
import re
import sys

PROTOCOL = "optum-frontend/0.1"
IR_VERSION = "0.1.0"
NAME = "zapier"

CORE_APPS = {"filter", "formatter", "paths", "delay", "code", "schedule", "digest", "looping", "subzap", "utilities",
             "email", "rss", "lookuptable"}
# Storage by Zapier: values kept by Zapier between runs. A store, read and written, not logic: data that
# lives only inside the glue, and moves with it when it's replaced.


def major_minor(version):
    return ".".join(version.split(".")[:2])


def describe():
    return {"protocol": PROTOCOL, "name": NAME, "version": "0.1.0", "file_patterns": ["*.json"], "languages": ["zapier"]}


# ---- shared id rules (must match Core/src/http.cpp) ----

def http_node_id(url):
    """Same rules as optum::http_node_id: drop scheme, default port, query, fragment."""
    m = re.match(r"^(https?)://(.*)$", url)
    if not m:
        return ""
    scheme, rest = m.group(1), re.split(r"[?#]", m.group(2), maxsplit=1)[0]
    host, _, path = rest.partition("/")
    path = "/" + path if path or rest.endswith("/") else ""
    if not host or "{}" in host:
        return ""
    if (scheme == "https" and host.endswith(":443")) or (scheme == "http" and host.endswith(":80")):
        host = host.rsplit(":", 1)[0]
    while len(path) > 1 and path.endswith("/"):
        path = path[:-1]
    if path == "/":
        path = ""
    return "http:" + host.lower() + path


def sql_store_id(table):
    for schema in ("public.", "dbo.", "main."):
        if len(table) > len(schema) and table[: len(schema)].lower() == schema:
            table = table[len(schema):]
            break
    return "sql:" + table


SQL_APPS = {"postgresql", "postgres", "mysql", "sqlserver", "microsoftsqlserver"}


def expression_to_template(value):
    """Zapier maps fields with {{step__field}}: unknown parts become {}."""
    if not isinstance(value, str):
        return None
    return re.sub(r"\{\{.*?\}\}", "{}", value).strip()


def app_name(app):
    """'HubSpotCLIAPI@2.1.0' -> 'hubspot'; 'GoogleSheetsV2CLIAPI' -> 'googlesheets'; 'WebHooksCLIAPI' -> 'webhooks'."""
    a = str(app).split("@", 1)[0]
    a = re.sub(r"CLIAPI$|API$", "", a)
    a = re.sub(r"V\d+$", "", a)
    return a.lower()


def steps_of(zap):
    """The zap's steps in order: from "nodes" (parent_id chains) or "steps" (a list)."""
    nodes = zap.get("nodes")
    if isinstance(nodes, dict):
        items = [n for n in nodes.values() if isinstance(n, dict)]
        by_id = {str(n.get("id")): n for n in items}
        out = []
        for n in items:
            parent = n.get("parent_id")
            out.append((n, str(parent) if parent is not None and str(parent) in by_id else None))
        return out
    steps = zap.get("steps")
    if isinstance(steps, list):
        out, prev = [], None
        for n in steps:
            if not isinstance(n, dict):
                continue
            parent = n.get("parent_id")
            out.append((n, str(parent) if parent is not None else prev))
            prev = str(n.get("id"))
        return out
    return []


def is_export(doc):
    return isinstance(doc, dict) and isinstance(doc.get("zaps"), list)


class Builder:
    def __init__(self):
        self.nodes = {}
        self.edges = {}

    def node(self, id_, kind, name, **extra):
        n = self.nodes.setdefault(id_, {"id": id_, "kind": kind, "name": name, "frontend": NAME})
        n.update(extra)

    def edge(self, a, b, kind, **extra):
        e = self.edges.setdefault((a, b, kind), {"from": a, "to": b, "kind": kind, "frontend": NAME})
        e.update(extra)

    def graph(self, source):
        return {"ir_version": IR_VERSION, "source": source, "nodes": list(self.nodes.values()), "edges": list(self.edges.values())}


def add_zap(b, zap, rel, warn):
    zid = str(zap.get("id") or zap.get("title") or "zap")
    prog = "zapier:" + zid
    b.node(prog, "program", str(zap.get("title") or zid), loc={"file": rel}, attrs={"status": str(zap.get("status", ""))})
    ids = {}
    steps = steps_of(zap)
    for n, parent in steps:
        sid = str(n.get("id"))
        app = app_name(n.get("app", ""))
        action = str(n.get("action", ""))
        step = f"{prog}/{sid} {app}.{action}"
        ids[sid] = step
        type_of = str(n.get("type_of", ""))
        attrs = {"app": str(n.get("app", "")), "action": action, "type_of": type_of}
        if parent is None and type_of == "read":  # the zap's first step: what starts it
            attrs["trigger"] = "webhook" if app == "webhooks" and "hook" in action else "poll"
        if n.get("paused"):
            attrs["disabled"] = True
        b.node(step, "step", f"{sid} {app}.{action}", loc={"file": rel}, attrs=attrs)
        b.edge(prog, step, "defines")
    for n, parent in steps:
        sid = str(n.get("id"))
        if parent is not None and parent in ids:
            b.edge(ids[parent], ids[sid], "triggers")
        add_step_effects(b, ids[sid], n, rel, warn)


def add_step_effects(b, step, n, rel, warn):
    app = app_name(n.get("app", ""))
    action = str(n.get("action", ""))
    type_of = str(n.get("type_of", ""))
    params = n.get("params") if isinstance(n.get("params"), dict) else {}
    if app in CORE_APPS or type_of == "filter":
        return
    if app == "storage":
        store = "zapier-storage:" + str(params.get("store") or "default")
        b.node(store, "store", "Storage by Zapier", attrs={"persistent": True, "kept_by": "zapier"})
        reads = type_of in ("read", "search") or action.startswith(("get", "retrieve", "list"))
        key = params.get("key")
        attrs = {"operation": action}
        if isinstance(key, str) and key:
            attrs["keys"] = [key]
        b.edge(step, store, "reads" if reads else "writes", attrs=attrs)
        return
    if app == "webhooks":
        if "hook" in action:  # catch hook: data sent to the zap, not a call out
            return
        url = expression_to_template(params.get("url", ""))
        method = str(params.get("method", action if action in ("get", "post", "put", "patch", "delete") else "post")).upper()
        node_id = http_node_id(url or "")
        if not node_id:
            warn(f"{rel}: step '{step}': can't tell which host '{params.get('url')}' calls")
            return
        conf = "inferred" if "{}" in node_id else "exact"
        b.node(node_id, "external", node_id[5:], confidence=conf)
        b.edge(step, node_id, "reads" if method in ("GET", "HEAD", "OPTIONS") else "sends_to", confidence=conf, attrs={"method": method})
        return
    if app in SQL_APPS:
        table = params.get("table")
        if not isinstance(table, str) or not table:
            warn(f"{rel}: step '{step}': a database step without a table is not analysed yet")
            return
        store = sql_store_id(table)
        b.node(store, "store", store[4:])
        b.edge(step, store, "reads" if type_of in ("read", "search") else "writes", attrs={"operation": action})
        return
    ext = "saas:" + app
    b.node(ext, "external", app, attrs={"service": app})
    b.edge(step, ext, "reads" if type_of in ("read", "search") else "sends_to", attrs={"operation": action} if action else {})


def extract(request):
    root = request["root"]
    b = Builder()
    warnings = []
    for rel in request["files"]:
        try:
            with open(os.path.join(root, rel), encoding="utf-8") as f:
                doc = json.load(f)
        except (OSError, ValueError):
            continue
        if is_export(doc):
            for zap in doc["zaps"]:
                if isinstance(zap, dict):
                    add_zap(b, zap, rel, warnings.append)
    for w in warnings:
        print(w, file=sys.stderr)
    return b.graph(root)


def main(argv):
    if len(argv) != 2 or argv[1] not in ("describe", "extract"):
        print("usage: optum_zapier.py describe|extract  (extract reads a request on stdin)", file=sys.stderr)
        return 2
    if argv[1] == "describe":
        out = describe()
    else:
        request = json.load(sys.stdin)
        if major_minor(str(request.get("protocol", ""))) != major_minor(PROTOCOL):
            print(f"unsupported protocol {request.get('protocol')!r}", file=sys.stderr)
            return 3
        out = extract(request)
    json.dump(out, sys.stdout)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
