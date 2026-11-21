#!/usr/bin/env python3
"""A local mock of the back end, for building and testing screens (optum suite). Generated: do not
edit. It serves the records in data.json (pseudonymised: no real person's data) under the same paths
the real system uses, and enforces the lifecycle Optum learned from the recordings: a status change
the recordings never showed is refused (409), so a screen can't offer a button the back end won't
accept. Changes live in memory only.

    python3 mock_server.py [--port 8099]
"""
import argparse
import http.server
import json
import os
import re

DATA = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "data.json")))


class Mock(http.server.BaseHTTPRequestHandler):
    def find(self):
        for res in DATA["resources"]:
            m = re.fullmatch(re.escape(res["base"]) + r"(?:/([^/]+))?/?", self.path.split("?")[0])
            if m:
                return res, m.group(1)
        return None, None

    def reply(self, status, body):
        raw = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("content-type", "application/json")
        self.send_header("content-length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def do_GET(self):
        res, rid = self.find()
        if not res:
            return self.reply(404, {"error": "no such endpoint in this mock"})
        if rid is None:
            return self.reply(200, list(res["records"].values()))
        rec = res["records"].get(rid)
        return self.reply(200, rec) if rec else self.reply(404, {"error": f"no {res['name']} {rid}"})

    def body(self):
        n = int(self.headers.get("content-length", 0))
        return json.loads(self.rfile.read(n) or b"{}")

    def do_PUT(self):
        res, rid = self.find()
        if not res or rid is None or rid not in res["records"]:
            return self.reply(404, {"error": "no such record"})
        rec, change = res["records"][rid], self.body()
        new = change.get("status")
        if new is not None and new != rec.get("status") and [rec.get("status"), new] not in res["transitions"]:
            return self.reply(409, {"error": f"{rec.get('status')} -> {new} was never seen; allowed from "
                                             f"{rec.get('status')}: {[b for a, b in res['transitions'] if a == rec.get('status')]}"})
        rec.update(change)
        return self.reply(200, rec)

    def do_POST(self):
        res, rid = self.find()
        if not res or rid is not None:
            return self.reply(404, {"error": "no such endpoint in this mock"})
        rec = self.body()
        first = res["states"][0] if res["states"] else None
        if first and rec.get("status", first) != first:
            return self.reply(409, {"error": f"a new record in {res['base']} starts as {first}"})
        new_id = str(max([int(k) for k in res["records"] if k.isdigit()] + [0]) + 1)
        rec = {**rec, "id": int(new_id), **({"status": first} if first else {})}
        res["records"][new_id] = rec
        return self.reply(201, rec)

    def log_message(self, *args):
        pass


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8099)
    port = ap.parse_args().port
    print(f"mock back end on http://127.0.0.1:{port} ({', '.join(r['base'] for r in DATA['resources'])})", flush=True)
    http.server.ThreadingHTTPServer(("127.0.0.1", port), Mock).serve_forever()
