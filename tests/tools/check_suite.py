#!/usr/bin/env python3
"""optum suite: the builder's suite from recorded traffic. The OpenAPI document has the paths in use,
types.ts an interface per entity, the mock's data only pseudonymised records (never one a person's
data might be in), the page keeps a hostile label as data, and the mock back end refuses a status
change never seen (409) while accepting one that was.

    check_suite.py OPTUM_BINARY"""
import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

OPTUM = sys.argv[1]
evil = "</script><script>alert(1)</script><!--"
REAL = "real.person@example.com"


def rec(method, path, status, body, response, personal, client="staff-app"):
    r = {"recording_version": "0.1", "tool": "shop", "started": "2026-01-01T00:00:00Z", "duration_ms": 1, "method": method,
         "path": path, "query": {}, "client": client, "request": {"headers": {}, "body": body},
         "response": {"status": status, "headers": {"content-type": "application/json"}, "body": response}}
    if personal:
        r["personal"] = personal
    return r


lines = []
for i in range(1, 9):
    # Half pseudonymised (safe to serve), half not (a real person's data may be in it: never served).
    personal = "pseudonymised:test" if i % 2 else None
    email = f"tok{i}@pseudonym.invalid" if personal else REAL
    order = {"id": i, "status": "pending", "total": "9.50", "billing": {"email": email}, "line_items": [{"sku": "A", "quantity": 1}]}
    lines.append(rec("POST", "/wp-json/wc/v3/orders", 201, {"line_items": [{"sku": "A", "quantity": 1}]}, order, personal,
                     client=evil if i == 1 else "staff-app"))
    lines.append(rec("GET", f"/wp-json/wc/v3/orders/{i}", 200, None, order, personal))
    for new in ("processing", "completed"):
        order = {**order, "status": new}
        lines.append(rec("PUT", f"/wp-json/wc/v3/orders/{i}", 200, {"status": new}, order, personal))
    lines.append(rec("GET", "/wp-json/wc/v3/orders", 200, None, [order], personal))
model = {"model_version": "0.1", "components": [{"id": "n8n:winter-sale", "replaceability": {
    "class": "unknown", "reason": "never ran in the recorded window", "confidence": "none"}}]}

with tempfile.TemporaryDirectory() as d:
    recs, out = os.path.join(d, "recordings"), os.path.join(d, "suite")
    os.makedirs(recs)
    with open(os.path.join(recs, "shop.jsonl"), "w") as f:
        f.writelines(json.dumps(r) + "\n" for r in lines)
    json.dump(model, open(os.path.join(d, "model.json"), "w"))
    subprocess.run([OPTUM, "suite", "--model", os.path.join(d, "model.json"), "--recordings", recs, "-o", out],
                   check=True, capture_output=True)
    files = sorted(os.listdir(out))
    assert files == ["data.json", "index.html", "mock_server.py", "openapi.json", "suite.json", "types.ts"], files

    api = json.load(open(os.path.join(out, "openapi.json")))
    assert api["openapi"].startswith("3.1"), api["openapi"]
    assert set(api["paths"]) == {"/wp-json/wc/v3/orders", "/wp-json/wc/v3/orders/{id}"}, sorted(api["paths"])
    item = api["paths"]["/wp-json/wc/v3/orders/{id}"]
    assert set(item) == {"get", "put"}, sorted(item)
    assert item["put"]["parameters"][0]["name"] == "id", item["put"]
    assert "status" in item["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"], "PUT's request fields"

    ts = open(os.path.join(out, "types.ts")).read()
    assert re.search(r"^export interface Order \{", ts, re.M), ts[:400]
    assert "status?: string;" in ts and "billing?:" in ts, "fields, typed and optional"

    data = json.load(open(os.path.join(out, "data.json")))
    orders = next(r for r in data["resources"] if r["name"] == "orders")
    assert sorted(orders["records"]) == ["1", "3", "5", "7"], f"only the pseudonymised records: {sorted(orders['records'])}"
    assert REAL not in open(os.path.join(out, "data.json")).read(), "no unpseudonymised record in the mock's data"
    assert orders["states"] == ["pending", "processing", "completed"], orders["states"]

    html = open(os.path.join(out, "index.html"), encoding="utf-8").read()
    # The page's script parses (when node is there to check it): a stray bracket would blank the page.
    import shutil
    if shutil.which("node"):
        script = html.rsplit("<script>", 1)[1].split("</script>", 1)[0]
        js = os.path.join(d, "page.js")
        open(js, "w", encoding="utf-8").write(script)
        r = subprocess.run(["node", "--check", js], capture_output=True, text=True)
        assert r.returncode == 0, "the page's script doesn't parse: " + r.stderr[-400:]
    assert html.startswith("<!DOCTYPE html>") and "/*SUITE_DATA*/" not in html
    assert evil not in html, "a hostile label never appears raw in the page"
    page = json.loads(re.search(r'<script id="suite-data" type="application/json">(.*?)</script>', html, re.S).group(1))
    assert page == json.load(open(os.path.join(out, "suite.json"))), "suite.json is the page's data"
    assert any(evil in by for u in page["usage"] for by in u["by"]), "the label survives as data"
    assert page["lifecycles"][0]["transitions"] == {"pending -> processing": 8, "processing -> completed": 8}, page["lifecycles"]
    assert page["never_used"] == [{"component": "n8n:winter-sale", "why": "never ran in the recorded window"}], page["never_used"]

    # The mock back end: the learned lifecycle, enforced.
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    mock = subprocess.Popen([sys.executable, os.path.join(out, "mock_server.py"), "--port", str(port)], stdout=subprocess.PIPE)
    try:
        mock.stdout.readline()  # listening
        base = f"http://127.0.0.1:{port}/wp-json/wc/v3/orders"

        def call(method, url, body=None):
            req = urllib.request.Request(url, method=method, data=None if body is None else json.dumps(body).encode(),
                                         headers={"content-type": "application/json"})
            try:
                with urllib.request.urlopen(req, timeout=5) as r:
                    return r.status, json.load(r)
            except urllib.error.HTTPError as e:
                return e.code, json.load(e)

        status, listing = call("GET", base)
        assert status == 200 and len(listing) == 4, (status, listing)
        status, body = call("PUT", f"{base}/1", {"status": "pending"})
        assert status == 409, "completed -> pending was never seen"
        status, rec1 = call("GET", f"{base}/1")
        assert rec1["status"] == "completed", rec1
        status, body = call("PUT", f"{base}/1", {"status": "refunded"})
        assert status == 409 and "never seen" in body["error"], (status, body)
        status, new = call("POST", base, {"line_items": []})
        assert status == 201 and new["status"] == "pending", (status, new)
        status, body = call("PUT", f"{base}/{new['id']}", {"status": "completed"})
        assert status == 409, "pending -> completed skips a step never skipped"
        status, body = call("PUT", f"{base}/{new['id']}", {"status": "processing"})
        assert status == 200 and body["status"] == "processing", (status, body)
        status, body = call("POST", base, {"status": "completed"})
        assert status == 409, "a new record starts in the first state"
        status, body = call("GET", f"{base}/2")
        assert status == 404, "an unpseudonymised record isn't served"
    finally:
        mock.terminate()
        mock.wait(timeout=5)

print("suite ok")
