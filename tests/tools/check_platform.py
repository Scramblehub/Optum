#!/usr/bin/env python3
"""The platform standards' pieces that need no database (the drills, testco/platform_drills.py,
prove the rest on the running test company): the platform's audit entries hash exactly as
`optum audit` does (so `optum audit verify` checks a service's audit), and migrations without a
way back are refused.

    check_platform.py OPTUM_BINARY"""
import datetime
import json
import os
import subprocess
import sys
import tempfile
import types

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.modules.setdefault("psycopg", types.ModuleType("psycopg"))  # the module imports it; these checks don't connect
sys.modules.setdefault("psycopg.sql", types.ModuleType("psycopg.sql"))
sys.path.insert(0, os.path.join(ROOT, "Core", "platform", "python"))
from optum_platform import Refused, entry_hash, migration_files, retention_plan, revert_plan  # noqa: E402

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


def change(before, after, table="handled_orders", key=None):
    return {"seq": 5, "action": "edit", "detail": {"table": table, "key": key or {"order_id": "41"}, "before": before, "after": after}}


# Revert: the plan for undoing one audited row change, and when it must be refused.
assert revert_plan(change({"charge": "a"}, {"charge": "b"}), {"order_id": "41", "charge": "b", "total": 3}) == ("update", {"charge": "a"})
assert revert_plan(change(None, {"charge": "b"}), {"order_id": "41", "charge": "b"}) == ("delete", None)
assert revert_plan(change({"charge": "a"}, None), None) == ("insert", {"charge": "a"})
for entry, current, said in [(change({"charge": "a"}, {"charge": "b"}), {"charge": "c"}, "now 'c'"),  # changed since
                             (change({"charge": "a"}, {"charge": "b"}), None, "is gone"),
                             (change({"charge": "a"}, None), {"charge": "a"}, "exists again"),
                             ({"seq": 6, "action": "migrate_up", "detail": {"before": 0, "after": 1}}, None, "not a row change")]:
    try:
        revert_plan(entry, current)
        raise AssertionError(f"a revert that should be refused ({said}) was planned")
    except Refused as e:
        assert said in str(e), str(e)

# Retention: only declared, unregulated tables with a period are ever deleted from.
now = datetime.datetime(2026, 11, 21, tzinfo=datetime.timezone.utc)
plan = retention_plan({"_comment": "x", "handled_orders": {"keep_days": 730, "date_column": "handled_at", "regulated": False},
                       "tax": {"keep_days": 1, "date_column": "issued_at", "regulated": True}}, now)
assert plan == {"handled_orders": now - datetime.timedelta(days=730)}, plan
for bad in ({"platform_audit": {"keep_days": 1, "date_column": "at"}}, {"t": {"date_column": "x"}}, {"t": {"keep_days": -1, "date_column": "x"}}):
    try:
        retention_plan(bad, now)
        raise AssertionError(f"retention policy {bad} was accepted")
    except Refused:
        pass
print("platform: its audit chain verifies with optum audit; migrations need a way back; reverts are planned only for rows "
      "still as the audit left them; retention never plans regulated or platform tables")
