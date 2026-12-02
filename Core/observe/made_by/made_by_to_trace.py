#!/usr/bin/env python3
"""made_by.bt's records (bpftrace -f json) into edges from the function that made each request to what
it reached, and from each HTTP endpoint to the function that handled it on the server: `py:client.push_order -> http:127.0.0.1:8901/api/invoices`, `py:client.record_order ->
sql:orders`, `js:service.js#saveInvoice -> http:127.0.0.1:8902/ledger` (kind sends_to), and
`http:127.0.0.1:8901/api/invoices -> js:service.js#handleInvoice` (kind triggers). Node ids as Optum's
graph names them (docs/ir.md), so the edges join the static graph's http: and sql: nodes.

The handler: the function writing the response (a write starting "HTTP/1."), joined to the request it
answers by the connection: the request's local address and port are the response's remote ones, and
the other way round; on a connection carrying several requests, the n-th response answers the n-th
request. Both ends must be observed (their processes in made_by.bt's scope).

The function: of the frames recorded at the write (16 for Python, 10 for Node), the nearest that is the
program's own (under --root, outside node_modules and site-packages). A write with none on its stack
(Node writes a request later, from its event loop, once the connection is up) is credited to the
function that opened the connection, whose stack was recorded at connect (inside http.request()):
exact for a connection per request; with keep-alive, the function that opened it. Node defers even
the connect (to its next tick), so the last resort is the stack that created the socket's libuv handle,
synchronously inside http.request() (uv_tcp_init_ex), followed to the descriptor through
uv_tcp_connect and the connect system call. Counted apart in stats (by_the_writing_stack,
by_the_connecting_stack, by_the_socket_creating_stack); one with none is left unattributed.

    python3 made_by_to_trace.py out.json --root DIR [--v8-logs DIR --graph GRAPH.json] -o edges.json

--v8-logs and --graph name JavaScript functions: V8's code log per process (node --log-code
--logfile=DIR/v8-%p.log --no-logfile-per-isolate) and the graph of the same source (optum graph).

--n8n PID=EVENTLOG (with --clock, the wall clock minus the probe's monotonic one, in seconds) credits
the n8n process's requests to the flow step running when each was written (made_by_n8n.py); give the
graph with the n8n adapter's steps (optum graph --adapter Core/adapters/n8n/optum_n8n.py).
"""
import argparse
import base64
import collections
import json
import os
import re
import socket
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "lang", "php"))
import made_by_n8n  # noqa: E402
import made_by_php  # noqa: E402

# The request line; its end (" HTTP/1.1") can be past the bytes captured (a long query string).
HTTP = re.compile(rb"^(GET|POST|PUT|PATCH|DELETE|HEAD|OPTIONS) (/\S*)")
TABLE = re.compile(r"\b(?:into|update|from|join)\s+([A-Za-z_][\w.]*)", re.I)
ID_SEGMENT = re.compile(r"^(\d+|[0-9a-f]{8}-[0-9a-f-]{27,})$", re.I)  # numbers and UUIDs, as infer templates them


def unescape(s):
    """bpftrace's %r: printable bytes as they are, the rest as \\xNN."""
    out, i = bytearray(), 0
    while i < len(s):
        if s[i] == "\\" and s[i + 1:i + 2] == "x":
            out.append(int(s[i + 2:i + 4], 16))
            i += 4
        else:
            out += s[i].encode("latin-1", "replace")
            i += 1
    return bytes(out)


def escape(raw):
    """Bytes as bpftrace's %r prints them (unescape's inverse): printable ASCII as is, the rest \\xNN."""
    return "".join(chr(c) if 32 <= c < 127 and c != 92 else f"\\x{c:02x}" for c in raw)


def from_observer(d, maps, printfs):
    """One line of optum-observe --made-by (Core/observe/made_by.hpp) into what made_by.bt's output
    gives: its records and maps. Transitional, until this converter moves into the C++ core."""
    k = d["kind"]
    if k == "made_by.write":
        pid, tid, ns = d["pid"], d["tid"], d["ns"]
        (la, lp), (ra, rp) = d["local"], d["remote"]
        raw = base64.b64decode(d["bytes"])
        printfs.append(f"MADEBY {d['lang']} {pid} {tid} {ns} {d['fd']} {la} {lp} {ra} {rp} {escape(raw)}")
        for i, f in enumerate(d["stack"]):
            maps.setdefault("@stack", {})[f"{pid},{tid},{ns},{i}"] = f
        if d["lang"] == "py":
            maps.setdefault("@wctx", {})[f"{pid},{ns}"] = d["ctx"]
        elif d["lang"] == "php":
            maps.setdefault("@wreq", {})[f"{pid},{ns}"] = d["ctx"]
            maps.setdefault("@phpb", {})[str(pid)] = d.get("build", 0)
    elif k == "made_by.connect":
        pid, fd = d["pid"], d["fd"]
        addr, port = d["remote"]
        maps.setdefault("@peer", {})[f"{pid},{fd}"] = [port, addr]
        cs = maps.setdefault("@cstack", {})
        for key in [x for x in cs if x.startswith(f"{pid},") and x.split(",")[2] == str(fd)]:
            del cs[key]  # a new connection on this descriptor: the old one's stack is gone
        for i, f in enumerate(d["stack"]):
            cs[f"{pid},{d['tid']},{fd},{i}"] = f
        if d.get("handle"):
            maps.setdefault("@fdhandle", {})[f"{pid},{fd}"] = d["handle"]
    elif k == "made_by.tls":
        pid, ns = d["pid"], d["ns"]
        if d["failed"]:
            maps.setdefault("@sslfail", {})[f"{pid},{ns}"] = 1
        else:
            maps.setdefault("@sslfd", {})[f"{pid},{ns}"] = d["fd"]
            maps.setdefault("@ssltup", {})[f"{pid},{ns}"] = [*d["local"], *d["remote"]]
    elif k == "made_by.stack":
        pid, tid, ns, key = d["pid"], d["tid"], d["ns"], d["key"]
        name = {"handle": "@hstack", "url": "@ustack", "ref": "@rstack", "task": "@tstack"}.get(d["at"])
        if not name:
            return
        if d["at"] == "ref":
            maps.setdefault("@refh", {})[f"{pid},{ns}"] = key
        if d["at"] == "task":
            maps.setdefault("@tctx", {})[f"{pid},{ns}"] = key
        k2 = key if d["at"] == "handle" else ns
        for i, f in enumerate(d["stack"]):
            maps.setdefault(name, {})[f"{pid},{tid},{k2},{i}"] = f
    elif k == "made_by.name" and d["lang"] == "py":
        maps.setdefault("@pyq", {})[str(d["addr"])] = d["name"]
        maps.setdefault("@pyf", {})[str(d["addr"])] = d["file"]
    elif k == "made_by.name" and d["lang"] == "php":
        v = d["addr"]
        key = f"{d['pid']},{v >> 48},{v & ((1 << 48) - 1)}"
        maps.setdefault("@phpn", {})[key] = d["name"]
        if d.get("scope"):
            maps.setdefault("@phpc", {})[key] = d["scope"]
        maps.setdefault("@phpf", {})[key] = d["file"]


def package_base(root):
    base = os.path.realpath(root)
    while os.path.exists(os.path.join(base, "__init__.py")) and os.path.dirname(base) != base:
        base = os.path.dirname(base)
    return base


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("records")
    ap.add_argument("--root", required=True)
    ap.add_argument("--v8-logs")
    ap.add_argument("--graph")
    ap.add_argument("--deployment", help="names a request's server by its port when its Host header wasn't captured")
    ap.add_argument("--n8n", action="append", default=[], metavar="PID=EVENTLOG",
                    help="an n8n process and its event log (only its n8n.node.* lines are read)")
    ap.add_argument("--php-build", type=int, help="PHP: only the processes of this build (made_by_probe.sh's PHPROOTS, from 0)")
    ap.add_argument("--php-dispatcher", action="append", default=[], metavar="CLASS::METHOD",
                    help="PHP: a router's dispatch frame (the company's own); the frame it calls is the handler")
    ap.add_argument("--clock", type=float, default=0.0, help="wall clock minus the probe's clock, in seconds")
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--ir", help="also write the edges as an Optum graph (docs/ir.md), to merge with the static one")
    a = ap.parse_args()
    root = os.path.realpath(a.root)
    base = package_base(root)

    maps, printfs = {}, []
    for line in open(a.records):
        d = json.loads(line)
        if d.get("type") == "map":
            maps.update(d["data"])
        elif d.get("type") == "printf":
            printfs.append(d["data"])
        elif str(d.get("kind", "")).startswith("made_by."):
            from_observer(d, maps, printfs)
    # Each record one line: "MADEBY lang pid tid time fd la lp ra rp " and the bytes written.
    records = []
    for p in printfs:
        if p.startswith("MADEBY "):
            f = p.split(" ", 10)
            records.append((" ".join(f[:10]), f[10] if len(f) > 10 else ""))
    stack, cstack = collections.defaultdict(dict), collections.defaultdict(dict)
    for k, v in maps.get("@stack", {}).items():
        pid, tid, ns, i = k.split(",")
        stack[(pid, tid, ns)][int(i)] = int(v)
    for k, v in maps.get("@cstack", {}).items():
        pid, tid, fd, i = k.split(",")
        cstack[(pid, fd)][int(i)] = int(v)
    hstack = collections.defaultdict(dict)  # Node: the stack at each socket handle's creation
    for k, v in maps.get("@hstack", {}).items():
        pid, tid, h, i = k.split(",")
        hstack[(pid, h)][int(i)] = int(v)
    # Node fetch: the stack at each URL parse (made_by.bt), by process, in time order.
    ustack = collections.defaultdict(lambda: collections.defaultdict(dict))  # pid -> ts -> {i: frame}
    for k, v in maps.get("@ustack", {}).items():
        pid, tid, ts, i = k.split(",")
        ustack[pid][int(ts)][int(i)] = int(v)
    # Node keep-alive: the stack at each socket.ref() (made_by_keepalive.bt), by handle, in time order.
    refs = collections.defaultdict(lambda: collections.defaultdict(dict))  # (pid, handle) -> ts -> {i: frame}
    refh = {tuple(k.split(",")): str(v) for k, v in maps.get("@refh", {}).items()}
    for k, v in maps.get("@rstack", {}).items():
        pid, tid, ts, i = k.split(",")
        if (pid, ts) in refh:
            refs[(pid, refh[(pid, ts)])][int(ts)][int(i)] = int(v)
    # TLS (made_by_tls.bt): the descriptor each SSL_write's ciphertext went out on, by the record's time.
    sslfd = {tuple(k.split(",")): str(v) for k, v in maps.get("@sslfd", {}).items()}
    # Python asyncio (made_by_asyncio.bt): the stack that created each task, by the task's context, and
    # the context running at each write.
    tctx = {tuple(k.split(",")): str(v) for k, v in maps.get("@tctx", {}).items()}
    tstack = collections.defaultdict(lambda: collections.defaultdict(dict))  # (pid, context) -> ts -> {i: frame}
    for k, v in maps.get("@tstack", {}).items():
        pid, tid, ts, i = k.split(",")
        if (pid, ts) in tctx:
            tstack[(pid, tctx[(pid, ts)])][int(ts)][int(i)] = int(v)
    wctx = {tuple(k.split(",")): str(v) for k, v in maps.get("@wctx", {}).items()}
    sslfail = {tuple(k.split(",")) for k in maps.get("@sslfail", {})}
    # A TLS record's connection, from the ciphertext's write (its header has no socket yet).
    ssltup = {}
    for k, v in maps.get("@ssltup", {}).items():
        v = v if isinstance(v, list) else [v[str(i)] for i in range(4)]
        ssltup[tuple(k.split(","))] = tuple(str(x) for x in v)
    fdhandle = {tuple(k.split(",")): str(v) for k, v in maps.get("@fdhandle", {}).items()}
    pyq, pyf = maps.get("@pyq", {}), maps.get("@pyf", {})
    peers = {}
    for k, v in maps.get("@peer", {}).items():
        pid, fd = k.split(",")
        port, addr = v if isinstance(v, list) else (v["0"], v["1"])
        peers[(pid, fd)] = f"{socket.inet_ntoa(struct.pack('<I', int(addr)))}:{port}"

    def own(path):
        path = os.path.realpath(path[7:] if path.startswith("file://") else path)
        if not path.startswith(root + os.sep) or "/node_modules/" in path or "/site-packages/" in path or "/vendor/" in path:
            return None
        return path

    # PHP: each frame recorded as its zend_function's address with the request's number in the top 16
    # bits (made_by_stack.bt.in); names by process, request and function.
    phpn, phpc, phpf = (maps.get(m, {}) for m in ("@phpn", "@phpc", "@phpf"))
    phpb = {str(k): int(v) for k, v in maps.get("@phpb", {}).items()}

    def php_name(pid, v):  # a frame's own name, Class::function (or function), wherever it lives
        k = f"{pid},{v >> 48},{v & ((1 << 48) - 1)}"
        cls = phpc.get(k, "")
        return (cls + "::" if cls else "") + phpn.get(k, "")

    def php_node(pid, v):
        if a.php_build is not None and phpb.get(pid) != a.php_build:
            return None
        k = f"{pid},{v >> 48},{v & ((1 << 48) - 1)}"
        f = phpf.get(k, "")
        path = own(f) if f else None
        if not path:
            return None
        name, cls = phpn.get(k, ""), phpc.get(k, "")
        if name == "{main}":
            return "php:" + os.path.relpath(path, root)
        return "php:" + (cls + "::" if cls else "") + name

    def py_node(code):
        f, q = pyf.get(str(code), ""), pyq.get(str(code), "")
        path = own(f) if f else None
        if not path or not path.endswith(".py"):
            return None
        mod = os.path.relpath(path, base)[:-3].replace(os.sep, ".")
        mod = mod[: -len(".__init__")] if mod.endswith(".__init__") else mod
        if q == "<module>":
            return "py:" + mod
        q = re.sub(r"(\.)?<[^>]*>$", "", re.sub(r"\.<locals>", "", q))
        return "py:" + mod + ("." + q if q else "")

    # JavaScript: each process's functions from V8's log, mapped to the graph by the lines that enclose them.
    js_fns, spans = collections.defaultdict(dict), collections.defaultdict(list)
    if a.v8_logs:
        for name in os.listdir(a.v8_logs):
            m = re.match(r"v8-(\d+)\.log$", name)
            if m:
                fns = js_fns[m.group(1)]
                for line in open(os.path.join(a.v8_logs, name), errors="replace"):
                    # The garbage collector moves functions (a long-running server's, mostly): each
                    # move logged (sfi-move,from,to), the name follows. The old address is kept too: a
                    # stack recorded before the move holds it.
                    if line.startswith("sfi-move,"):
                        f = line.rstrip("\n").split(",")
                        try:
                            frm, to = int(f[1], 16), int(f[2], 16)
                        except (IndexError, ValueError):
                            continue
                        if frm in fns:
                            fns[to] = fns[frm]
                    elif line.startswith("code-creation,"):
                        f = line.rstrip("\n").split(",")
                        if len(f) >= 9:
                            try:
                                js_fns[m.group(1)][int(f[7], 16)] = f[6].strip()
                            except ValueError:
                                pass
    if a.graph:
        for n in json.load(open(a.graph))["nodes"]:
            if n.get("frontend") == "js" and "loc" in n and n["kind"] in ("function", "module"):
                spans[n["loc"]["file"]].append((n["loc"].get("line", 1), n["loc"].get("end_line", 10**9), n["id"]))

    graph_edges = [(e["from"], e["to"], e["kind"]) for e in json.load(open(a.graph))["edges"]] if a.graph else []
    n8n = made_by_n8n.Layer(dict(x.split("=", 1) for x in a.n8n), int(a.clock * 1e9), graph_edges)

    def js_text(pid, sfi):
        return js_fns.get(pid, {}).get(sfi - 1 if sfi & 1 else sfi) or ""

    def js_node(pid, sfi):
        return js_text_node(js_fns.get(pid, {}).get(sfi - 1 if sfi & 1 else sfi))

    def js_text_node(text):  # "name file:line:col" (V8's code log, the Node preload's marker) -> the graph's id
        m = re.match(r"^(.*?)\s*(\S+):(\d+):(\d+)$", text or "")
        path = own(m.group(2)) if m else None
        if not path:
            return None
        rel, line, best = os.path.relpath(path, root), int(m.group(3)), None
        for s, e, i in spans.get(rel, []):
            if s <= line <= e and (best is None or s >= best[0]):
                best = (s, i)
        return best[1] if best else None

    # fetch() calls: the URL parse that builds the call's Request (a frame named Request, or undici's
    # _Request, above one named fetch: not undici's other parses, such as a new pool's origin), with a
    # function of the program below it, in time order per process; each is used once, by the
    # first request undici writes after it (the order fetch was called in is the order undici sends
    # in, for one caller at a time; overlapping fetches to several servers can be matched out of order).
    fetches = collections.defaultdict(list)  # pid -> [(ts, maker)]
    for pid, by_ts in ustack.items():
        for ts in sorted(by_ts):
            frames = [by_ts[ts][i] for i in sorted(by_ts[ts])]
            names = [js_text(pid, fr).split(" ")[0] for fr in frames]
            if "fetch" not in names or not any(n.lstrip("_") == "Request" for n in names[:names.index("fetch")]):
                continue
            below = frames[names.index("fetch") + 1:]
            maker = next((n for n in (js_node(pid, fr) for fr in below) if n), None)
            if maker:
                fetches[pid].append((ts, maker))
    fetch_used = collections.Counter()

    edges, stats = collections.Counter(), collections.Counter()
    unattributed = collections.Counter()
    requests_on, responses_on = collections.defaultdict(list), collections.defaultdict(list)  # connection -> [(time, ...)]
    # Each server's name, learned from the requests whose Host header was captured, by the address and
    # port they went to: a request cut off before its Host header (a long query string) is named by it.
    host_of = {}
    for head, data in records:
        f = head.split()
        h = re.search(rb"\r\n[Hh]ost: *([^\r\n]+)\r\n", unescape(data.rstrip("\n").lstrip(" ")))
        if h and len(f) >= 10:
            host_of[(f[8], f[9])] = h.group(1).decode()
    # The deployment's hosts, by port, where a port is one tool's only (a proxy answering for many
    # tools on their own ports, as the test company's recorder does).
    by_port = {}
    if a.deployment:
        ports = collections.defaultdict(set)
        for system in json.load(open(a.deployment)).get("systems", {}).values():
            for h in system.get("hosts", []):
                if ":" in h:
                    ports[h.rsplit(":", 1)[1]].add(h)
        by_port = {p: next(iter(hs)) for p, hs in ports.items() if len(hs) == 1}
    # PHP: each request's handler (lang/php/made_by_php.py), from any of its writes' stacks, by process and
    # request number; a response (written once PHP has finished) is credited to it.
    wreq = {tuple(k.split(",")): int(v) for k, v in maps.get("@wreq", {}).items()}
    php_handler = {}
    for head, _ in records:
        _, lang, pid, tid, ns = head.split()[:5]
        if lang != "php" or (pid, ns) not in wreq:
            continue
        frames = [stack[(pid, tid, ns)][i] for i in sorted(stack.get((pid, tid, ns), {}))]
        h = made_by_php.handler([php_name(pid, f) for f in frames], set(a.php_dispatcher))
        if h:
            fr = next(f for f in frames if php_name(pid, f) == h)
            node = php_node(pid, fr)
            if node:
                php_handler[(pid, wreq[(pid, ns)])] = node

    # The Node preload's markers (optum_node_preload.js): by process and thread, in time order, each with
    # the socket's local port and the caller, written just before the request on that socket.
    markers = collections.defaultdict(list)
    for head, data in records:
        if data.startswith("OPTUM-MADEBY1 "):
            _, _, pid, tid, ns = head.split()[:5]
            # Up to its newline: the probe reads a fixed length, past the line are the buffer's old bytes.
            f = unescape(data.rstrip("\n").lstrip(" ")).decode("utf-8", "replace").split("\n", 1)[0].split(" ", 2)
            if len(f) == 3:
                markers[(pid, tid)].append((int(ns), f[1], f[2]))
    named_line = {}  # an HTTP request line -> (time, process, Host) of its latest write with a Host header
    sql_kind = None
    for head, data in records:
        _, lang, pid, tid, ns, fd, la, lp, ra, rp = head.split()
        conn = (la, lp, ra, rp)  # this end's view: local, remote (all 0 for a TLS record: no socket at SSL_write yet)
        if (pid, ns) in sslfail:  # an SSL_write that wrote nothing (the handshake was not done)
            stats["tls_retries_dropped"] += 1
            continue
        fd = sslfd.get((pid, ns), fd)  # an SSL_write's header holds the SSL object, not a descriptor
        if (pid, ns) in ssltup:
            la, lp, ra, rp = conn = ssltup[(pid, ns)]
        raw = unescape(data.rstrip("\n").lstrip(" "))
        # What the write reached.
        m = HTTP.match(raw)
        response = raw.startswith(b"HTTP/1.")
        if response:
            target = None
        elif m:
            method, path = m.group(1).decode(), m.group(2).decode().split("?")[0]
            host_m = re.search(rb"\r\n[Hh]ost: *([^\r\n]+)\r\n", raw)
            line = raw.split(b"\r\n", 1)[0]
            host = host_m.group(1).decode() if host_m else host_of.get((ra, rp)) or by_port.get(rp)
            if host:
                named_line[line] = (int(ns), pid, host)
            elif line in named_line and named_line[line][1] != pid and int(ns) - named_line[line][0] < 10**9:
                # Not named by its own bytes (a long query string pushed the Host header past those
                # captured): the same request line written by another process just before, which a proxy
                # is forwarding, names it.
                host = named_line[line][2]
                stats["named_by_the_request_it_forwards"] += 1
            else:
                host = f"{socket.inet_ntoa(struct.pack('<I', int(ra)))}:{rp}" if ra != "0" else peers.get((pid, fd), "unknown")
            segs = ["{}" if ID_SEGMENT.match(s) else s for s in path.split("/")]
            target = "http:" + host.lower() + "/".join(segs).rstrip("/")
        elif rp == "3306" and len(raw) > 5 and raw[3] == 0 and raw[4] in (3, 22):
            # MySQL: COM_QUERY or COM_STMT_PREPARE, the statement after the packet's 5-byte head, cut at
            # the packet's own length (mysqlnd reuses its buffer: past it are an older query's bytes).
            n = raw[0] | raw[1] << 8 | raw[2] << 16
            text = raw[5:4 + n].decode("utf-8", "replace")
            t = TABLE.search(text.replace("`", ""))
            if not t:
                stats["sql_without_a_table"] += 1
                continue
            target = "sql:" + t.group(1).split(".")[-1]
            sql_kind = "reads" if re.match(r"\s*(select|with|show)\b", text, re.I) else "writes"
        elif raw[:1] in (b"Q", b"P") and not response:
            n = struct.unpack(">I", raw[1:5])[0] if len(raw) >= 5 else 0
            text = raw[5:5 + max(n - 4, 0)].split(b"\0")[-2 if raw[:1] == b"P" else 0].decode("utf-8", "replace") if raw[:1] == b"P" \
                else raw[5:5 + max(n - 5, 0)].decode("utf-8", "replace")
            t = TABLE.search(text)
            if not t:
                stats["sql_without_a_table"] += 1  # BEGIN, COMMIT, SET...
                continue
            target = "sql:" + re.sub(r"^(public|dbo|main)\.", "", t.group(1), flags=re.I)
            sql_kind = "reads" if re.match(r"\s*(select|with)\b", text, re.I) else "writes"
        else:
            continue
        # Who made it: the nearest frame that is the program's own.
        def first_own(frames):
            for fr in frames:
                if lang == "py" and pyq.get(str(fr)) == "Handle._run":
                    break  # asyncio's event loop: below it is whoever runs the loop, not the task's code
                n = py_node(fr) if lang == "py" else php_node(pid, fr) if lang == "php" else js_node(pid, fr)
                if n:
                    return n
            return None

        maker = first_own([stack[(pid, tid, ns)][i] for i in sorted(stack.get((pid, tid, ns), {}))])
        if lang == "php" and (pid, wreq.get((pid, ns))) in php_handler:
            # PHP: the request's handler, not the database layer nearest the write.
            maker = php_handler[(pid, wreq[(pid, ns)])]
            stats["php_by_the_routed_handler"] += 1
        if response:
            # The handler: whoever is writing the response (a server writes it in its own handler).
            responses_on[(conn[2], conn[3], conn[0], conn[1])].append((int(ns), maker))  # keyed by the client's view
            stats["responses"] += 1
            continue
        stats["requests"] += 1
        if maker:
            stats["by_the_writing_stack"] += 1
        else:
            # Python asyncio: a task wrote it from the event loop; the function that asked for the task
            # (the stack at its creation, made_by_asyncio.bt).
            made = tstack.get((pid, wctx.get((pid, ns))), {}) if lang == "py" else {}
            for ts in sorted((t for t in made if t <= int(ns)), reverse=True)[:1]:
                maker = first_own([made[ts][i] for i in sorted(made[ts])])
                if maker:
                    stats["by_the_task_creating_stack"] += 1
        edge_kind = None
        if not maker and lang == "js" and markers.get((pid, tid)):
            # The Node preload: the caller its marker named, the latest on this thread before the write,
            # for this socket (its local port).
            for t, port, site in reversed(markers[(pid, tid)]):
                if t <= int(ns) and port == lp:
                    maker = js_text_node(site)
                    if maker:
                        stats["by_the_preload"] += 1
                    break
        if not maker and n8n.owns(pid) and target.startswith("http:"):
            # n8n: the flow step running when it was written, from n8n's own event log.
            maker, edge_kind = n8n.maker(pid, int(ns), target)
        if not maker and lang == "js" and any("undici" in js_text(pid, fr) for fr in stack.get((pid, tid, ns), {}).values()):
            # Written by undici (fetch): the next fetch call not yet matched, made before this write.
            q = fetches.get(pid, [])
            if fetch_used[pid] < len(q) and q[fetch_used[pid]][0] <= int(ns):
                maker = q[fetch_used[pid]][1]
                fetch_used[pid] += 1
                stats["by_the_fetch_calling_stack"] += 1
        if not maker:
            # Written later (Node's event loop). A socket reused from the keep-alive pool: the function
            # that handed the request to it, at the socket.ref() just before (the latest before this write).
            h = fdhandle.get((pid, fd))
            for ts in sorted((t for t in refs.get((pid, h), {}) if t <= int(ns)), reverse=True)[:1]:
                maker = first_own([refs[(pid, h)][ts][i] for i in sorted(refs[(pid, h)][ts])])
                if maker:
                    stats["by_the_reusing_stack"] += 1
            # Otherwise who opened the connection.
            if not maker:
                maker = first_own([cstack[(pid, fd)][i] for i in sorted(cstack.get((pid, fd), {}))])
                if maker:
                    stats["by_the_connecting_stack"] += 1
            if not maker:
                maker = first_own([hstack[(pid, h)][i] for i in sorted(hstack.get((pid, h), {}))]) if h else None
                if maker:
                    stats["by_the_socket_creating_stack"] += 1
        # Every request is joined to its response, made by a function of the program or not: a proxy's
        # (the test company's recorder) forwarded request still names the endpoint its handler answers.
        if target.startswith("http:"):
            requests_on[conn].append((int(ns), target))
        if not maker:
            unattributed[target] += 1
            stats["made_by_no_function_of_the_program"] += 1
            continue
        edges[(maker, target, edge_kind or (sql_kind if target.startswith("sql:") else "sends_to"))] += 1
    # Each HTTP request joined to the response on the same connection, in order: the endpoint triggers
    # the function that answered.
    for conn, reqs in requests_on.items():
        resps = sorted(responses_on.get(conn, []))
        for (t_req, target), (t_resp, handler) in zip(sorted(reqs), resps):
            if handler:
                edges[(target, handler, "triggers")] += 1
                stats["requests_joined_to_their_handler"] += 1
            else:
                stats["responses_by_no_function_of_the_program"] += 1
    stats.update(n8n.stats)
    json.dump({"observed_by": "eBPF (made_by.bt): the function running when each request (or response) was written", "stats": dict(stats),
               "edges": [{"from": f, "to": t, "kind": k, "count": n} for (f, t, k), n in sorted(edges.items())],
               "unattributed": [{"to": t, "count": n} for t, n in sorted(unattributed.items())]}, open(a.out, "w"), indent=1)
    if a.ir:
        # As an Optum graph: functions, http: endpoints (external) and sql: tables (stores), with the
        # observed edges, so `optum merge static.json observed.json` adds them to the static graph.
        kind_of = lambda i: "external" if i.startswith("http:") else "store" if i.startswith("sql:") \
            else "step" if i.startswith("n8n:") else "function"  # noqa: E731
        ids = sorted({x for f, t, _ in edges for x in (f, t)})
        json.dump({"ir_version": "0.1.0", "source": root,
                   "nodes": [{"id": i, "kind": kind_of(i), "name": i.split(":", 1)[1], "confidence": "observed", "frontend": "observe"}
                             for i in ids],
                   "edges": [{"from": f, "to": t, "kind": k, "confidence": "observed", "frontend": "observe",
                              "attrs": {"count": n, "via": "observed: the function running when it was written"}}
                             for (f, t, k), n in sorted(edges.items())]}, open(a.ir, "w"), indent=1)
    print(json.dumps(dict(stats)), file=sys.stderr)


if __name__ == "__main__":
    main()
