#!/usr/bin/env python3
"""The platform standards' pieces that need no database (the drills, testco/platform_drills.py,
prove the rest on the running test company): the platform's audit entries hash exactly as
`optum audit` does (so `optum audit verify` checks a service's audit), and migrations without a
way back are refused.

    check_platform.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile
import types

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.modules.setdefault("psycopg", types.ModuleType("psycopg"))  # the module imports it; these checks don't connect
sys.path.insert(0, os.path.join(ROOT, "Core", "platform", "python"))
from optum_platform import entry_hash, migration_files  # noqa: E402

OPTUM = sys.argv[1]
with tempfile.TemporaryDirectory() as d:
    log, prev = os.path.join(d, "audit.jsonl"), ""
    with open(log, "w", encoding="utf-8") as f:
        for i, (action, before, after) in enumerate([("migrate_up", 0, 1), ("order_handled", None, {"invoice": 7, "total": 18.5}),
                                                     ("note", "café", {"names": ["Zoë", "Ana"], "n": [1, 2.25]})], 1):
            e = {"seq": i, "at": "2026-11-21T12:00:00Z", "actor": "orders-service", "action": action,
                 "subject": "orders", "detail": {"before": before, "after": after}, "prev": prev}
            e["hash"] = prev = entry_hash(e)
            f.write(json.dumps(e, ensure_ascii=False) + "\n")
    out = subprocess.run([OPTUM, "audit", "verify", log], capture_output=True, text=True)
    assert out.returncode == 0, f"optum audit verify rejects the platform's chain: {out.stderr}"
    lines = open(log, encoding="utf-8").read().splitlines()
    lines[1] = lines[1].replace('"invoice": 7', '"invoice": 8')
    open(log, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    assert subprocess.run([OPTUM, "audit", "verify", log], capture_output=True).returncode == 1, "an edit is caught"

    mig = os.path.join(d, "migrations")
    os.makedirs(mig)
    open(os.path.join(mig, "0001_a.up.sql"), "w").write("create table a (x int);")
    open(os.path.join(mig, "0001_a.down.sql"), "w").write("drop table a;")
    assert list(migration_files(mig)) == [1]
    open(os.path.join(mig, "0002_b.up.sql"), "w").write("create table b (x int);")
    try:
        migration_files(mig)
        raise AssertionError("a migration with no down file was accepted")
    except ValueError:
        pass
print("platform: its audit chain verifies with optum audit; migrations need a way back")
