#!/usr/bin/env python3
"""optum-observe reads the server name and protocols from the hello that opens a TLS connection, as
real TLS libraries make it (Python's OpenSSL in memory; Node and curl over a local socket, where
installed), and tells a hello cut short and plain HTTP apart. No eBPF, no privileges (--read-hello).

    check_tls_hello.py OPTUM_OBSERVE_BINARY"""
import shutil
import socket
import ssl
import subprocess
import sys
import threading
import json

OBS = sys.argv[1]
fails = []
check = lambda c, w: c or fails.append(w)  # noqa: E731


def read(b):
    return json.loads(subprocess.run([OBS, "--read-hello"], input=b, capture_output=True).stdout)


def openssl_hello(name, alpn=None):
    ctx = ssl.create_default_context()
    if alpn:
        ctx.set_alpn_protocols(alpn)
    i, o = ssl.MemoryBIO(), ssl.MemoryBIO()
    s = ctx.wrap_bio(i, o, server_hostname=name)
    try:
        s.do_handshake()
    except ssl.SSLWantReadError:
        pass
    return o.read()


def captured(cmd):
    """The first record a client writes to a local socket."""
    srv = socket.socket()
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    port = srv.getsockname()[1]
    got = {}

    def accept():
        c, _ = srv.accept()
        c.settimeout(3)
        data = b""
        try:
            while len(data) < 5 or len(data) < 5 + int.from_bytes(data[3:5], "big"):
                d = c.recv(65536)
                if not d:
                    break
                data += d
        except OSError:
            pass
        got["b"] = data
        c.close()

    t = threading.Thread(target=accept)
    t.start()
    try:
        subprocess.run([x.replace("PORT", str(port)) for x in cmd], capture_output=True, timeout=10)
    except subprocess.TimeoutExpired:
        pass
    t.join(5)
    srv.close()
    return got.get("b", b"")


r = read(openssl_hello("api.stripe.com", ["h2", "http/1.1"]))
check(r == {"result": "ok", "server_name": "api.stripe.com", "alpn": ["h2", "http/1.1"]}, f"OpenSSL with ALPN: {r}")
r = read(openssl_hello("optum-54ntv2ki.myshopify.com"))
check(r["result"] == "ok" and r["server_name"] == "optum-54ntv2ki.myshopify.com" and r["alpn"] == [], f"OpenSSL: {r}")
check(read(openssl_hello("api.stripe.com")[:40])["result"] == "need_more", "a hello cut short waits for the rest")
check(read(b"GET / HTTP/1.1\r\nHost: x\r\n\r\n")["result"] == "not_tls", "plain HTTP isn't a hello")
check(read(b"\x00\x00\x00\x08\x04\xd2\x16\x2f")["result"] == "not_tls", "a Postgres SSL request isn't a hello")
ran = ["openssl"]
if shutil.which("node"):
    r = read(captured(["node", "-e", "require('tls').connect({host:'127.0.0.1',port:PORT,servername:'api.hubapi.com',ALPNProtocols:['h2']})"
                                     ".on('error',()=>{});setTimeout(()=>process.exit(0),500)"]))
    check(r == {"result": "ok", "server_name": "api.hubapi.com", "alpn": ["h2"]}, f"Node: {r}")
    ran.append("node")
if shutil.which("curl"):
    r = read(captured(["curl", "-s", "-m", "2", "--resolve", "api.airtable.com:PORT:127.0.0.1", "https://api.airtable.com:PORT/"]))
    check(r["result"] == "ok" and r["server_name"] == "api.airtable.com", f"curl: {r}")
    ran.append("curl")
if fails:
    print("FAIL:\n  " + "\n  ".join(fails))
    sys.exit(1)
print("TLS hellos read: " + ", ".join(ran))
