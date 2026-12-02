#!/usr/bin/env python3
"""A poll answered again and again holds its items once (the Workshop limits audit, #7: optum model
took 11.6 GB on the test company, nearly all of it the shop's repeated list of every order). The same
100 orders polled once and polled 300 times: what infer learns is the same (fields, statuses, the
records per status), apart from how many calls were made, and the memory stays close to one poll's,
not 300 times it.

    check_recording_memory.py OPTUM_BINARY"""
import json
import os
import resource
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731

orders = [{"id": i, "status": "completed" if i % 3 else "processing", "total": f"{i * 1.5:.2f}",
           "billing": {"first_name": "A", "city": "Springfield", "postcode": "00000"},
           "line_items": [{"id": i * 10 + k, "product_id": k, "quantity": 1, "total": "1.50", "meta_data": [{"key": "k", "value": "v" * 40}]}
                          for k in range(5)]} for i in range(1, 101)]


def recording(d, polls):
    os.makedirs(os.path.join(d, "rec"))
    with open(os.path.join(d, "rec", "shop.jsonl"), "w") as f:
        for p in range(polls):
            f.write(json.dumps({"recording_version": "0.1", "tool": "shop", "started": f"2026-11-20T{10 + p // 3600:02d}:{p // 60 % 60:02d}:{p % 60:02d}.000Z",
                                "duration_ms": 5, "method": "GET", "path": "/orders", "query": {}, "request": {"headers": {}, "body": None},
                                "response": {"status": 200, "headers": {}, "body": orders}, "client": "poller"}) + "\n")


def infer(d):
    before = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
    # A sanitizer build keeps freed memory in quarantine, which isn't the program's: turned off here.
    env = dict(os.environ, ASAN_OPTIONS=(os.environ.get("ASAN_OPTIONS", "") + ":quarantine_size_mb=0").lstrip(":"))
    subprocess.run([OPTUM, "infer", os.path.join(d, "rec"), "-o", os.path.join(d, "spec"), "-q"], check=True, env=env)
    peak = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss  # the largest child so far (KB)
    spec = json.load(open(os.path.join(d, "spec", "shop.spec.json")))
    for op in spec["operations"].values():  # what differs by design: how many calls, and when
        for k in ("calls", "clients", "statuses", "first_seen", "last_seen"):
            op.pop(k, None)
    return spec, max(peak, before), os.path.getsize(os.path.join(d, "rec", "shop.jsonl"))


with tempfile.TemporaryDirectory() as one, tempfile.TemporaryDirectory() as many:
    recording(one, 1)
    recording(many, 300)
    s1, m1, _ = infer(one)
    s300, m300, size = infer(many)
    check(s1 == s300, "300 polls teach the same as one (fields, statuses, records per status)")
    check(s300["statuses_seen"]["orders"] == {"completed": 67, "processing": 33}, f"records per status, each once: {s300['statuses_seen']}")
    # 300 polls are ~300 times the text of one; held as parsed JSON they would take several times that.
    check(m300 < m1 + size // 1024, f"memory {m300} KB for 300 polls ({size // 1024} KB of text), {m1} KB for one")

print("recording memory: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
