#!/usr/bin/env python3
"""optum made-by on a made-up stream of the observer's events (optum-observe --made-by): every way a
request is credited, without root or eBPF. The live checks, with the observer itself, are in the lab VM
(tools/lab/check_made_by*.sh with MADE_BY_OBSERVER=1).

Covered: a Python client's request named by its Host header and joined to the Python handler that
answered it on the mirrored connection; a Postgres query (reads) and a parse (writes); a PHP request's
queries credited to the frame a company's router called (--php-dispatcher), and its MySQL statement
cut at the packet's length; Go's net/http (a native frame named c:<file>#<symbol>, joined to its
request's caller); asyncio (the task's creator); the Node preload's marker; an n8n step
from its event log, with the edge kind of the static graph; a write with no frame of the program,
credited to the stack at connect; a TLS record joined to its ciphertext's connection, and one that
wrote nothing, dropped; a request with none of these, left unattributed.

    check_made_by.py OPTUM_BINARY"""
import base64
import json
import os
import socket
import struct
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731

ip = lambda a: struct.unpack("<I", socket.inet_aton(a))[0]  # noqa: E731  as the kernel keeps it
CLI, SRV = ip("10.0.0.1"), ip("10.0.0.2")
events = []


def write(lang, pid, ns, data, stack=(), local=(0, 0), remote=(0, 0), fd=3, tid=None, ctx=0, build=0, tls=False):
    events.append({"kind": "made_by.write", "lang": lang, "pid": pid, "tid": tid or pid, "ns": ns, "fd": fd,
                   "local": list(local), "remote": list(remote), "ctx": ctx, "build": build, "tls": tls,
                   "stack": list(stack), "bytes": base64.b64encode(data).decode()})


def name(lang, pid, addr, n, f, scope=""):
    events.append({"kind": "made_by.name", "lang": lang, "pid": pid, "addr": addr, "name": n, "scope": scope, "file": f})


def pg(tag, sql):
    body = (b"\0" + sql + b"\0\0\0") if tag == b"P" else sql + b"\0"
    return tag + struct.pack(">I", len(body) + 4) + body


# Python: client.push_order (under urllib) posts to svc:8080; the server's Handler.do_POST answers.
name("py", 10, 1, "HTTPConnection.send", "/usr/lib/python3.12/http/client.py")
name("py", 10, 2, "push_order", "/app/client.py")
name("py", 20, 3, "Handler.do_POST", "/app/server.py")
write("py", 10, 100, b"POST /api/orders/42 HTTP/1.1\r\nHost: svc:8080\r\n\r\n", [1, 2], (CLI, 5000), (SRV, 8080))
write("py", 20, 110, b"HTTP/1.1 200 OK\r\n\r\n", [3], (SRV, 8080), (CLI, 5000))
# Postgres: a query and a parse.
write("py", 10, 120, pg(b"Q", b"select * from public.orders"), [2], (CLI, 5001), (SRV, 5432))
write("py", 10, 121, pg(b"P", b"insert into invoices values ($1)"), [2], (CLI, 5001), (SRV, 5432))
# PHP: Router::dispatch called InvoiceController::create, whose query runs in Store::run; MySQL's
# packet is followed by an older query's bytes (mysqlnd reuses its buffer).
q = 7
for addr, n, sc, f in [(1 | q << 48, "dispatch", "Router", "/app/lib.php"), (2 | q << 48, "create", "InvoiceController", "/app/lib.php"),
                       (3 | q << 48, "run", "Store", "/app/lib.php")]:
    name("php", 30, addr, n, f, sc)
stmt = b"INSERT INTO invoices VALUES (1)"
write("php", 30, 130, struct.pack("<I", len(stmt) + 1)[:3] + b"\0\x03" + stmt + b"FROM customers", [3 | q << 48, 2 | q << 48, 1 | q << 48],
      (CLI, 5002), (SRV, 3306), ctx=q)
# Laravel: Route::run -> runController -> ControllerDispatcher::dispatch -> Controller::callAction (the
# framework's) -> the action; the query made in the framework's database layer. The handler is the
# first of the program's own frames below the dispatcher (not the framework's callAction, nor the
# program's repository nearest the query).
q2 = 9
V = "/app/vendor/laravel/framework/src/Illuminate"
for addr, n, sc, f in [(1 | q2 << 48, "run", "Illuminate\\Routing\\Route", V + "/Routing/Route.php"),
                       (2 | q2 << 48, "runController", "Illuminate\\Routing\\Route", V + "/Routing/Route.php"),
                       (3 | q2 << 48, "dispatch", "Illuminate\\Routing\\ControllerDispatcher", V + "/Routing/ControllerDispatcher.php"),
                       (4 | q2 << 48, "callAction", "Illuminate\\Routing\\Controller", V + "/Routing/Controller.php"),
                       (5 | q2 << 48, "store", "App\\Http\\Controllers\\OrderController", "/app/app/Http/Controllers/OrderController.php"),
                       (6 | q2 << 48, "find", "App\\Repositories\\OrderRepository", "/app/app/Repositories/OrderRepository.php"),
                       (7 | q2 << 48, "select", "Illuminate\\Database\\Connection", V + "/Database/Connection.php")]:
    name("php", 31, addr, n, f, sc)
stmt2 = b"select * from `orders` where `id` = ?"
write("php", 31, 135, struct.pack("<I", len(stmt2) + 1)[:3] + b"\0\x03" + stmt2, [a | q2 << 48 for a in (7, 6, 5, 4, 3, 2, 1)],
      (CLI, 5011), (SRV, 3306), ctx=q2)
# asyncio: a task created by fetch_all writes from the event loop (Handle._run below: not the task's code).
name("py", 40, 4, "Handle._run", "/usr/lib/python3.12/asyncio/events.py")
name("py", 40, 5, "<module>", "/app/main.py")
name("py", 40, 6, "fetch_all", "/app/main.py")
events.append({"kind": "made_by.stack", "at": "task", "lang": "py", "pid": 40, "tid": 40, "ns": 140, "key": 99, "stack": [6, 5]})
write("py", 40, 141, b"GET /items HTTP/1.1\r\nHost: api\r\n\r\n", [4, 5], (CLI, 5003), (SRV, 80), ctx=99)
# The Node preload: its marker names the caller for local port 5004.
write("js", 50, 150, b"OPTUM-MADEBY1 5004 pushRefund /app/client.js:12:3\n")
write("js", 50, 151, b"POST /refunds HTTP/1.1\r\nHost: pay\r\n\r\n", [], (CLI, 5004), (SRV, 443))
# n8n: the request written while "Create invoice" ran (wall clock = probe clock + --clock).
write("js", 60, 2_000_000_000, b"POST /jsonrpc HTTP/1.1\r\nHost: acct\r\n\r\n", [], (CLI, 5005), (SRV, 8069))
# n8n: two steps overlap (another execution's "Notify" runs too): the one whose static edge reaches
# the endpoint wins; a request outside every step is left unattributed.
write("js", 60, 2_100_000_000, b"POST /hook HTTP/1.1\r\nHost: chat\r\n\r\n", [], (CLI, 5012), (SRV, 80))
write("js", 60, 9_000_000_000, b"POST /jsonrpc HTTP/1.1\r\nHost: acct\r\n\r\n", [], (CLI, 5013), (SRV, 8069))
# Written with no frame of the program on the stack: the stack at connect.
events.append({"kind": "made_by.connect", "lang": "py", "pid": 10, "tid": 10, "ns": 160, "fd": 9, "remote": [SRV, 9000], "stack": [2], "handle": 0})
write("py", 10, 161, b"GET /late HTTP/1.1\r\nHost: late\r\n\r\n", [1], (CLI, 5006), (SRV, 9000), fd=9)
# TLS: a record joined to its ciphertext's connection; one that wrote nothing.
write("py", 10, 170, b"GET /secure HTTP/1.1\r\nHost: bank\r\n\r\n", [2], tls=True)
events.append({"kind": "made_by.tls", "pid": 10, "ns": 170, "fd": 11, "local": [CLI, 5007], "remote": [SRV, 443], "failed": False})
write("py", 10, 171, b"GET /retry HTTP/1.1\r\nHost: bank\r\n\r\n", [2], tls=True)
events.append({"kind": "made_by.tls", "pid": 10, "ns": 171, "fd": 0, "local": [0, 0], "remote": [0, 0], "failed": True})
# Go: net/http writes from its connection's goroutine (no frame of the program); the stack at
# persistConn.roundTrip, keyed by the *Request that the write carries as its ctx.
name("native", 70, 0x401000, "net/http.(*persistConn).writeLoop", "/usr/lib/go/src/net/http/transport.go")
name("native", 70, 0x402000, "main.pushOrder", "/app/client.go")
events.append({"kind": "made_by.stack", "at": "go_request", "lang": "native", "pid": 70, "tid": 71, "ns": 185, "key": 0xc000123,
               "stack": [0x401000, 0x402000]})
write("native", 70, 186, b"POST /orders HTTP/1.1\r\nHost: shop\r\n\r\n", [0x401000], (CLI, 5010), (SRV, 80), tid=72, ctx=0xc000123)
# No Host header captured: the deployment names the server by its port.
write("py", 10, 175, b"POST /entries HTTP/1.1\r\nContent-Type: application/json", [2], (CLI, 5009), (SRV, 7000))
# None of the program's frames, anywhere.
write("py", 10, 180, b"GET /nobody HTTP/1.1\r\nHost: x\r\n\r\n", [1], (CLI, 5008), (SRV, 80), fd=12)

with tempfile.TemporaryDirectory() as d:
    ev = os.path.join(d, "events.jsonl")
    with open(ev, "w") as f:
        f.write('{"kind":"connect","note":"a layer 1 event: skipped"}\n')
        for e in events:
            f.write(json.dumps(e) + "\n")
    graph = os.path.join(d, "graph.json")
    json.dump({"nodes": [{"id": "js:client.js#pushRefund", "kind": "function", "frontend": "js",
                          "loc": {"file": "client.js", "line": 10, "end_line": 20}}],
               "edges": [{"from": "n8n:wf1/Create invoice", "to": "http:acct/jsonrpc", "kind": "writes"},
                         {"from": "n8n:wf2/Notify", "to": "http:chat/hook", "kind": "sends_to"}]}, open(graph, "w"))
    log = os.path.join(d, "n8n.log")
    with open(log, "w") as f:  # the step from 1.5 s to 2.5 s on the wall clock (--clock 1000: 1001.5 s .. 1002.5 s)
        for ev_name, t in (("n8n.node.started", "1970-01-01T00:16:41.500Z"), ("n8n.node.finished", "1970-01-01T00:16:42.500Z")):
            f.write(json.dumps({"eventName": ev_name, "ts": t, "payload": {"executionId": "1", "workflowId": "wf1", "nodeName": "Create invoice"}}) + "\n")
        for ev_name, t in (("n8n.node.started", "1970-01-01T00:16:42.000Z"), ("n8n.node.finished", "1970-01-01T00:16:42.300Z")):
            f.write(json.dumps({"eventName": ev_name, "ts": t, "payload": {"executionId": "2", "workflowId": "wf2", "nodeName": "Notify"}}) + "\n")
    dep = os.path.join(d, "deployment.json")  # names a server by its port when no Host header was captured
    json.dump({"systems": {"ledger": {"hosts": ["ledger.internal:7000"]}, "other": {"note": "no hosts"}}}, open(dep, "w"))
    out, ir = os.path.join(d, "edges.json"), os.path.join(d, "ir.json")
    p = subprocess.run([OPTUM, "made-by", ev, "--root", "/app", "--graph", graph, "--php-dispatcher", "Router::dispatch",
                        "--n8n", f"60={log}", "--clock", "1000", "--deployment", dep, "-o", out, "--ir", ir], capture_output=True, text=True)
    check(p.returncode == 0, f"optum made-by failed: {p.stderr}")
    if p.returncode == 0:
        r = json.load(open(out))
        got = {(e["from"], e["to"], e["kind"]): e["count"] for e in r["edges"]}
        want = {
            ("py:client.push_order", "http:svc:8080/api/orders/{}", "sends_to"): 1,
            ("http:svc:8080/api/orders/{}", "py:server.Handler.do_POST", "triggers"): 1,
            ("py:client.push_order", "sql:orders", "reads"): 1,
            ("py:client.push_order", "sql:invoices", "writes"): 1,
            ("php:InvoiceController::create", "sql:invoices", "writes"): 1,
            ("php:App\\Http\\Controllers\\OrderController::store", "sql:orders", "reads"): 1,
            ("py:main.fetch_all", "http:api/items", "sends_to"): 1,
            ("js:client.js#pushRefund", "http:pay/refunds", "sends_to"): 1,
            ("n8n:wf1/Create invoice", "http:acct/jsonrpc", "writes"): 1,
            ("n8n:wf2/Notify", "http:chat/hook", "sends_to"): 1,
            ("py:client.push_order", "http:late/late", "sends_to"): 1,
            ("py:client.push_order", "http:bank/secure", "sends_to"): 1,
            ("py:client.push_order", "http:ledger.internal:7000/entries", "sends_to"): 1,
            ("c:client.go#main.pushOrder", "http:shop/orders", "sends_to"): 1,
        }
        for k, n in want.items():
            check(got.get(k) == n, f"missing or miscounted {k}: {got.get(k)}")
        for k in got:
            check(k in want, f"unexpected edge {k}")
        s = r["stats"]
        check(s.get("tls_retries_dropped") == 1, f"the failed TLS write isn't dropped: {s}")
        check(s.get("php_by_the_routed_handler") == 2, f"PHP's handler rule: {s}")
        check(s.get("by_the_task_creating_stack") == 1 and s.get("by_the_preload") == 1 and s.get("n8n_by_the_running_step") == 2 and s.get("n8n_no_step") == 1
              and s.get("by_the_connecting_stack") == 1 and s.get("by_the_go_round_trip") == 1, f"maker sources: {s}")
        check(r["unattributed"] == [{"to": "http:acct/jsonrpc", "count": 1}, {"to": "http:x/nobody", "count": 1}], f"unattributed: {r['unattributed']}")
        g = json.load(open(ir))
        kinds = {n["id"]: n["kind"] for n in g["nodes"]}
        check(kinds.get("sql:orders") == "store" and kinds.get("n8n:wf1/Create invoice") == "step"
              and kinds.get("http:pay/refunds") == "external", f"IR node kinds: {kinds}")

print("made-by convert: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
