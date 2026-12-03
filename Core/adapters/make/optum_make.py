#!/usr/bin/env python3
"""Optum frontend adapter for Make (formerly Integromat) scenario blueprints (docs/protocol.md).

Reads blueprint JSON files (a scenario's "Export blueprint") and describes them as a graph, as the
n8n adapter does:
  - each scenario is a `program` node, `make:<name>`
  - each module is a `step`, `make:<name>/<module id> <module>`, defined by its scenario
  - the flow's order is a `triggers` edge between steps; a router's routes each continue from it
  - HTTP modules reach `external` nodes with the ids Optum's code frontends use (`http:<host><path>`)
  - database modules with a table reach `store` nodes (`sql:<table>`)
  - an app's modules (HubSpot, Google Sheets, Slack...) reach `external` nodes `saas:<app>`: a
    module whose action reads (get, list, search, watch) `reads`, any other `sends_to`

The blueprint format is read as Make documents and exports it (flow, module, mapper, routes);
checked here on blueprints written to that shape, not yet on a customer's.

Python 3.8+, standard library only. Run `optum_make.py describe` or `optum_make.py extract`.
"""
import json
import os
import re
import sys

PROTOCOL = "optum-frontend/0.1"
IR_VERSION = "0.1.0"
NAME = "make"

# Make's own apps: logic and plumbing, not a connection to another system.
CORE_APPS = {"builtin", "util", "json", "regexp", "math", "text", "datetime", "flow", "tools", "csv", "xml", "html", "markdown",
             "array", "iterator", "aggregator", "sleep", "email-parser"}
# Make's data stores: records kept by Make between runs. A store, read and written, not logic: data
# that lives only inside the glue, and moves with it when it's replaced.
DATASTORE_APPS = {"datastore", "datastore-internal"}
DATASTORE_READS = ("exist", "count")
TRIGGER_MODULES = {"gateway:CustomWebHook": "webhook", "gateway:CustomMailHook": "email"}
PLUMBING = {"gateway:WebhookRespond"}
SQL_APPS = {"postgres", "mysql", "microsoft-sql-server", "mssql"}
READ_WORDS = ("get", "list", "search", "watch", "read", "find", "retrieve", "select", "download")


def major_minor(version):
    return ".".join(version.split(".")[:2])


def describe():
    return {"protocol": PROTOCOL, "name": NAME, "version": "0.1.0", "file_patterns": ["*.json"], "languages": ["make"]}


# ---- shared id rules (must match Core/src/http.cpp and sql.cpp) ----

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


def expression_to_template(value):
    """Make maps values with {{ ... }}: unknown parts become {}."""
    if not isinstance(value, str):
        return None
    return re.sub(r"\{\{.*?\}\}", "{}", value).strip()


def is_blueprint(doc):
    return isinstance(doc, dict) and isinstance(doc.get("flow"), list) and all(isinstance(m, dict) for m in doc["flow"])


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


def add_blueprint(b, doc, rel, warn):
    name = str(doc.get("name") or os.path.splitext(os.path.basename(rel))[0])
    prog = "make:" + re.sub(r"\s+", "-", name.strip()).lower()
    meta = doc.get("metadata") if isinstance(doc.get("metadata"), dict) else {}
    b.node(prog, "program", name, loc={"file": rel}, attrs={"instant": bool(meta.get("instant", False))})

    def walk(flow, previous):
        """Each module in order; a router's routes each start from it. Returns the last step."""
        for m in flow:
            module = str(m.get("module", ""))
            mid = m.get("id")
            if not module or mid is None:
                continue
            step = f"{prog}/{mid} {module}"
            attrs = {"module": module}
            if module in TRIGGER_MODULES:
                attrs["trigger"] = TRIGGER_MODULES[module]
            elif previous is None and module.split(":", 1)[-1].lower().startswith("watch"):
                attrs["trigger"] = "poll"
            if m.get("disabled"):
                attrs["disabled"] = True
            b.node(step, "step", f"{mid} {module}", loc={"file": rel}, attrs=attrs)
            b.edge(prog, step, "defines")
            if previous is not None:
                b.edge(previous, step, "triggers")
            add_step_effects(b, step, module, m, rel, warn)
            routes = m.get("routes")
            if isinstance(routes, list):
                for r in routes:
                    if isinstance(r, dict) and isinstance(r.get("flow"), list):
                        walk(r["flow"], step)
            previous = step
        return previous

    walk(doc["flow"], None)


def add_step_effects(b, step, module, m, rel, warn):
    app, _, action = module.partition(":")
    mapper = m.get("mapper") if isinstance(m.get("mapper"), dict) else {}
    params = m.get("parameters") if isinstance(m.get("parameters"), dict) else {}
    if module in TRIGGER_MODULES or module in PLUMBING or app in CORE_APPS:
        return
    if app in DATASTORE_APPS:
        ds = params.get("datastore", mapper.get("datastore"))
        store = "make-datastore:" + (str(ds) if ds not in (None, "") else "unnamed")
        b.node(store, "store", f"Make data store {ds}" if ds not in (None, "") else "a Make data store",
               attrs={"persistent": True, "kept_by": "make"})
        reads = action.lower().startswith(READ_WORDS + DATASTORE_READS)
        b.edge(step, store, "reads" if reads else "writes", attrs={"operation": action})
        return
    if app == "http":
        url = expression_to_template(mapper.get("url", params.get("url", "")))
        method = str(mapper.get("method", params.get("method", "get"))).upper()
        node_id = http_node_id(url or "")
        if not node_id:
            warn(f"{rel}: step '{step}': can't tell which host '{mapper.get('url')}' calls")
            return
        conf = "inferred" if "{}" in node_id else "exact"
        b.node(node_id, "external", node_id[5:], confidence=conf)
        b.edge(step, node_id, "reads" if method in ("GET", "HEAD", "OPTIONS") else "sends_to", confidence=conf, attrs={"method": method})
        return
    if app in SQL_APPS:
        table = mapper.get("table", params.get("table"))
        if not isinstance(table, str) or not table:
            warn(f"{rel}: step '{step}': a database module without a table is not analysed yet")
            return
        store = sql_store_id(table)
        b.node(store, "store", store[4:])
        reads = action.lower().startswith(READ_WORDS)
        b.edge(step, store, "reads" if reads else "writes", attrs={"operation": action})
        return
    service = app.lower()
    ext = "saas:" + service
    b.node(ext, "external", service, attrs={"service": service})
    b.edge(step, ext, "reads" if action.lower().startswith(READ_WORDS) else "sends_to", attrs={"operation": action} if action else {})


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
        for d in doc if isinstance(doc, list) else [doc]:
            if is_blueprint(d):
                add_blueprint(b, d, rel, warnings.append)
    for w in warnings:
        print(w, file=sys.stderr)
    return b.graph(root)


def main(argv):
    if len(argv) != 2 or argv[1] not in ("describe", "extract"):
        print("usage: optum_make.py describe|extract  (extract reads a request on stdin)", file=sys.stderr)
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
