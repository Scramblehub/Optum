#!/usr/bin/env python3
"""The graph joins a web page's calls to the routes that answer them (the Workshop limits audit, #13):
Flask and FastAPI route decorators declare endpoints (the app's own, hostless: http:/api/orders) that
trigger their handlers; a relative fetch("/api/orders") is that endpoint, so client and server meet;
a call to a named host with the same path is joined too, inferred. And dynamic dispatch
(handlers[kind](x), getattr(obj, name)()) is recorded on its caller as unresolved, never guessed.

    check_graph_joins.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731

with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, "app"))
    os.makedirs(os.path.join(d, "web"))
    open(os.path.join(d, "app", "server.py"), "w").write('''from flask import Flask
app = Flask(__name__)

@app.route("/api/orders", methods=["POST"])
def create_order():
    return {}

@app.get("/api/orders/<int:order_id>")
def get_order(order_id):
    return {}

@router.delete("/api/orders/{order_id}")
def drop_order(order_id):
    return {}

def create(x):
    return x

HANDLERS = {"create": create}

def dispatch(kind, x):
    return HANDLERS[kind](x)

def by_name(obj, name):
    return getattr(obj, name)()
''')
    open(os.path.join(d, "web", "page.js"), "w").write('''async function placeOrder() {
  await fetch("/api/orders", { method: "POST", body: JSON.stringify({ sku: "A" }) });
}
async function showOrder(id) {
  await fetch(`/api/orders/${id}`);
}
async function external() {
  await fetch("http://localhost:5000/api/orders", { method: "POST" });
}
''')
    out = os.path.join(d, "g.json")
    subprocess.run([OPTUM, "graph", d, "-q", "-o", out], check=True)
    g = json.load(open(out))
    edges = {(e["from"], e["to"], e["kind"]): e for e in g["edges"]}
    check(("http:/api/orders", "py:app.server.create_order", "triggers") in edges, "@app.route declares its endpoint, which triggers its handler")
    check(edges.get(("http:/api/orders", "py:app.server.create_order", "triggers"), {}).get("attrs", {}).get("methods") == ["POST"], "with its methods")
    check(("http:/api/orders/{}", "py:app.server.get_order", "triggers") in edges, "@app.get, with <int:order_id> as {}")
    check(("http:/api/orders/{}", "py:app.server.drop_order", "triggers") in edges, "FastAPI-style @router.delete, with {order_id} as {}")
    check(("js:web/page.js#placeOrder", "http:/api/orders", "sends_to") in edges, "a relative fetch is the app's own endpoint: client and server meet")
    check(("js:web/page.js#showOrder", "http:/api/orders/{}", "reads") in edges, "a templated relative fetch too")
    j = edges.get(("http:localhost:5000/api/orders", "py:app.server.create_order", "triggers"))
    check(j is not None and j.get("confidence") == "inferred", f"a named host with the route's path is joined, inferred: {j}")
    unresolved = {n["id"]: n.get("attrs", {}).get("unresolved_calls", []) for n in g["nodes"]}
    check(any(u.get("dynamic") and u["name"] == "HANDLERS[kind]" for u in unresolved.get("py:app.server.dispatch", [])), "a dispatch table is unresolved, on its caller")
    check(any(u.get("dynamic") and u["name"].startswith("getattr(") for u in unresolved.get("py:app.server.by_name", [])), "so is getattr")
    check(not any(e["from"] == "py:app.server.dispatch" and e["kind"] == "calls" for e in g["edges"]), "and no call is guessed for it")

print("graph joins: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
