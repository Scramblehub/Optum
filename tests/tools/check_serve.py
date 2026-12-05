#!/usr/bin/env python3
"""optum serve: the builder's suite as a web app. Nothing without signing in; a wrong password
refused, and too many of them lock the name out; a name no account can have refused without being
logged; one address trying many names cut off, while others still sign in; a change only as JSON; the suite and its files; the
mock back end enforcing the learned lifecycle; viewers can't do an admin's things; a change to the
recordings rebuilds the suite (hot reload); signing out ends the session; the users file is 0600 and
never holds a password.

    check_serve.py OPTUM_BINARY"""
import json
import os
import socket
import stat
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

OPTUM = sys.argv[1]


def rec(i, status, started="2026-01-01T00:00:00Z"):
    order = {"id": i, "status": status, "total": "9.50"}
    return {"recording_version": "0.1", "tool": "shop", "started": started, "duration_ms": 1, "method": "PUT",
            "path": f"/wp-json/wc/v3/orders/{i}", "query": {}, "client": "staff", "personal": "pseudonymised:test",
            "request": {"headers": {}, "body": {"status": status}}, "response": {"status": 200, "headers": {}, "body": order}}


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


class Client:
    def __init__(self, base):
        self.base, self.cookie = base, None

    def call(self, method, path, body=None, content_type="application/json", headers=None):
        data = None if body is None else (body if isinstance(body, bytes) else json.dumps(body).encode())
        req = urllib.request.Request(self.base + path, method=method, data=data, headers=headers or {})
        if data is not None:
            req.add_header("Content-Type", content_type)
        if self.cookie:
            req.add_header("Cookie", self.cookie)
        try:
            with urllib.request.build_opener(NoRedirect).open(req, timeout=30) as r:
                status, headers, raw = r.status, r.headers, r.read()
        except urllib.error.HTTPError as e:
            status, headers, raw = e.code, e.headers, e.read()
        set_cookie = headers.get("Set-Cookie")
        if set_cookie and set_cookie.startswith("optum_session="):
            self.cookie = set_cookie.split(";")[0]
        try:
            return status, json.loads(raw), headers
        except ValueError:
            return status, raw.decode(errors="replace"), headers


with tempfile.TemporaryDirectory() as d:
    recs = os.path.join(d, "recordings")
    os.makedirs(recs)
    shop = os.path.join(recs, "shop.jsonl")
    with open(shop, "w") as f:
        for i in (1, 2, 3):
            for s in ("pending", "processing", "completed"):
                f.write(json.dumps(rec(i, s)) + "\n")
        f.write(json.dumps(rec(4, "pending")) + "\n")
    model = os.path.join(d, "model.json")
    json.dump({"model_version": "0.1", "components": []}, open(model, "w"))
    users = os.path.join(d, "config", "optum", "users.json")  # a folder that isn't there yet: made, owner only

    def add(name, role, pw):
        return subprocess.run([OPTUM, "users", "add", name, "--role", role, "--users", users], input=pw + "\n",
                              capture_output=True, text=True)

    # No admin yet: the server won't start.
    out = subprocess.run([OPTUM, "serve", "--model", model, "--recordings", recs, "--users", users, "--port", "0"],
                         capture_output=True, text=True, timeout=30)
    assert out.returncode != 0 and "no admin" in out.stderr, out.stderr
    assert add("admin", "admin", "short").returncode != 0, "a short password is refused"
    assert add("ad min", "admin", "long-enough-password").returncode != 0, "a name with a space is refused"
    assert add("admin", "admin", "admin-password-123").returncode == 0
    assert add("vee", "viewer", "viewer-password-123").returncode == 0
    assert stat.S_IMODE(os.stat(users).st_mode) == 0o600, oct(os.stat(users).st_mode)
    assert stat.S_IMODE(os.stat(os.path.dirname(users)).st_mode) == 0o700, "the folder made for it: its owner's only"
    assert "admin-password-123" not in open(users).read(), "the users file holds hashes only"
    listed = subprocess.run([OPTUM, "users", "list", "--users", users], capture_output=True, text=True).stdout
    assert listed.split() == ["admin", "admin", "vee", "viewer"], listed

    # With no --users: the file under $XDG_CONFIG_HOME (or ~/.config).
    xdg = os.path.join(d, "xdg")
    env = dict(os.environ, XDG_CONFIG_HOME=xdg)
    assert subprocess.run([OPTUM, "users", "add", "dee", "--role", "admin"], input="default-password-1\n", capture_output=True, text=True, env=env).returncode == 0
    assert os.path.exists(os.path.join(xdg, "optum", "users.json")), "the default users file"
    assert subprocess.run([OPTUM, "users", "list"], capture_output=True, text=True, env=env).stdout.split() == ["dee", "admin"]

    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    server = subprocess.Popen([OPTUM, "serve", "--model", model, "--recordings", recs, "--users", users, "--port", str(port)],
                              stderr=subprocess.PIPE, text=True)
    try:
        for line in server.stderr:
            if "serving" in line:
                break
        base = f"http://127.0.0.1:{port}"
        anon = Client(base)
        status, _, headers = anon.call("GET", "/suite/")
        assert status == 302 and headers["Location"] == "/login", (status, dict(headers))
        assert anon.call("GET", "/mock/wp-json/wc/v3/orders")[0] == 401
        assert anon.call("GET", "/suite/openapi.json")[0] == 302
        assert anon.call("GET", "/login")[0] == 200

        # Changes only as JSON: a cross-site form can't send it.
        assert anon.call("POST", "/api/login", b"user=admin&password=x", "application/x-www-form-urlencoded")[0] == 415
        assert anon.call("POST", "/api/login", {"user": "admin", "password": "wrong"})[0] == 401
        assert anon.call("POST", "/api/login", {"user": "nobody", "password": "wrong"})[0] == 401

        # Too many failures lock the name out, even with the right password after.
        lock = Client(base)
        for _ in range(5):
            lock.call("POST", "/api/login", {"user": "vee", "password": "wrong"})
        assert lock.call("POST", "/api/login", {"user": "vee", "password": "viewer-password-123"})[0] == 429

        # A name no account can have: refused, not hashed, never written to the log.
        assert anon.call("POST", "/api/login", {"user": "x\nsigned in: admin (admin)", "password": "p"})[0] == 401
        assert anon.call("POST", "/api/login", {"user": ["admin"], "password": "p"})[0] == 400
        assert anon.call("POST", "/api/login", {"user": "admin", "password": "p" * 5000})[0] == 413, "a sign-in body is small"
        assert anon.call("POST", "/api/login", {"user": "admin", "password": "p" * 2000})[0] == 400, "a password has a limit"

        # One address trying many names is cut off, even for a real name and password; others still sign in.
        spray = Client(base)
        far = {"CF-Connecting-IP": "203.0.113.9"}
        codes = [spray.call("POST", "/api/login", {"user": f"bad name {i}", "password": "p"}, headers=far)[0] for i in range(20)]
        assert codes == [401] * 20, codes
        assert spray.call("POST", "/api/login", {"user": "admin", "password": "admin-password-123"}, headers=far)[0] == 429
        near = Client(base)
        assert near.call("POST", "/api/login", {"user": "admin", "password": "admin-password-123"},
                         headers={"CF-Connecting-IP": "198.51.100.4"})[0] == 200, "another address isn't held up"

        admin = Client(base)
        status, me, headers = admin.call("POST", "/api/login", {"user": "admin", "password": "admin-password-123"})
        assert status == 200 and me["role"] == "admin", me
        flags = headers["Set-Cookie"]
        assert "HttpOnly" in flags and "SameSite=Strict" in flags, flags
        status, page, headers = admin.call("GET", "/suite/")
        assert status == 200 and "optum-served" in page and "Builder" in page, status
        assert "frame-ancestors 'none'" in headers["Content-Security-Policy"]
        assert admin.call("GET", "/suite/openapi.json")[0] == 200
        assert admin.call("GET", "/suite/..%2Fusers.json")[0] == 404, "only the suite's own files"

        # The mock: in memory, the learned lifecycle enforced.
        status, orders, _ = admin.call("GET", "/mock/wp-json/wc/v3/orders")
        assert status == 200 and len(orders) == 4, orders
        status, body, _ = admin.call("PUT", "/mock/wp-json/wc/v3/orders/4", {"status": "completed"})
        assert status == 409 and body["allowed"] == ["processing"], body
        assert admin.call("PUT", "/mock/wp-json/wc/v3/orders/4", {"status": "processing"})[0] == 200
        status, new, _ = admin.call("POST", "/mock/wp-json/wc/v3/orders", {"total": "1.00"})
        assert status == 201 and new["status"] == "pending" and new["id"] == 5, new
        assert admin.call("PUT", "/mock/wp-json/wc/v3/orders/4", b"status=x", "application/x-www-form-urlencoded")[0] == 415

        # Viewers use the suite and the mock, but can't do an admin's things. (vee is locked out: a
        # second viewer, added while the server runs: the users file is read at each sign-in.)
        assert add("val", "viewer", "viewer-password-456").returncode == 0
        viewer = Client(base)
        assert viewer.call("POST", "/api/login", {"user": "val", "password": "viewer-password-456"})[0] == 200
        assert viewer.call("GET", "/mock/wp-json/wc/v3/orders/4")[1]["status"] == "processing", "the mock's state is shared"
        assert viewer.call("POST", "/api/admin/reset-mock", {})[0] == 403
        assert viewer.call("POST", "/api/admin/rebuild", {})[0] == 403
        assert admin.call("POST", "/api/admin/reset-mock", {})[0] == 200
        assert viewer.call("GET", "/mock/wp-json/wc/v3/orders/4")[1]["status"] == "pending", "reset to the recordings"

        # Hot reload: a new recording rebuilds the suite.
        v0 = admin.call("GET", "/api/version")[1]["version"]
        with open(shop, "a") as f:
            f.write(json.dumps(rec(4, "cancelled", started="2026-01-02T00:00:00Z")) + "\n")
        for _ in range(40):
            time.sleep(0.25)
            if admin.call("GET", "/api/version")[1]["version"] != v0:
                break
        else:
            sys.exit("no rebuild after a recording changed")
        assert '"pending -> cancelled"' in admin.call("GET", "/suite/")[1], "the rebuilt suite has the new change"

        # Signing out ends the session.
        old = admin.cookie
        assert admin.call("POST", "/api/logout", {})[0] == 200
        admin.cookie = old  # the old cookie, kept: the session behind it is gone all the same
        assert admin.call("GET", "/api/version")[0] == 401, "the signed-out session is gone"
    finally:
        server.terminate()
        server.wait(timeout=10)
    log = server.stderr.read()
    assert "sign-in failed for 'admin'" in log, f"a real name's failure is logged: {log[-500:]}"
    assert "bad name" not in log and "for 'x" not in log, f"names no account can have aren't logged: {log[-500:]}"
print("serve ok")
