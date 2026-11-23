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
from optum_platform import Refused, Tx, entry_hash, migration_files, retention_plan, revert_plan  # noqa: E402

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


# People: no email ever enters the audit chain; forgetting a person makes their reference meaningless.
class Rows:
    def __init__(self, row=None):
        self.row = row

    def fetchone(self):
        return self.row


class FakeConn:
    """The few statements Tx sends, over two dicts: platform_people and platform_audit."""
    def __init__(self):
        self.people, self.audit = {}, []

    def execute(self, sql, params=None):
        if sql.startswith("insert into platform_people"):
            ref, ident = params
            if ident not in self.people.values():
                self.people[ref] = ident
        elif sql.startswith("select ref from platform_people"):
            return Rows(next(((r,) for r, i in self.people.items() if i == params[0]), None))
        elif sql.startswith("delete from platform_people"):
            ref = next((r for r, i in self.people.items() if i == params[0]), None)
            return Rows((self.people.pop(ref),) and (ref,) if ref else None)
        elif sql.startswith("select identity from platform_people"):
            return Rows((self.people[params[0]],) if params[0] in self.people else None)
        elif sql.startswith("select seq, hash from platform_audit"):
            return Rows((self.audit[-1]["seq"], self.audit[-1]["hash"]) if self.audit else None)
        elif sql.startswith("insert into platform_audit"):
            self.audit.append({"seq": params[0], "subject": params[4], "detail": json.loads(params[5]), "hash": params[7]})
        return Rows()


conn = FakeConn()
tx = Tx(conn, "lists-service")
tx.audit("lead_created", "Ann@Example.org", after={"email": "ann@example.org", "note": "ask ann@example.org"},
         table="leads", key={"email": "ann@example.org"})
entry = json.dumps(conn.audit[-1])
assert "example.org" not in entry, entry
ref = conn.audit[-1]["subject"]
assert ref.startswith("person:") and conn.audit[-1]["detail"]["key"]["email"] == ref, entry  # one person, one reference
assert tx.resolve(conn.audit[-1]["detail"])["key"] == {"email": "ann@example.org"}  # revert can still find the row
assert tx.forget("ANN@example.org ") and not tx.forget("ann@example.org")
assert "example.org" not in json.dumps(conn.audit[-1])  # the forgetting is audited by the reference too
try:
    tx.resolve(ref)
    raise AssertionError("a forgotten person's reference resolved")
except Refused:
    pass

# Kept services: backoff, limits, contracts, versions (docs/plans/kept-services.md).
from optum_platform.kept import (RateLimited, call_with_backoff, contract_diff, near_limit, retry_after_seconds,  # noqa: E402
                                 version_warnings)
slept = []
answers = iter([(429, {"Retry-After": "2"}, None), (503, {}, None), (200, {"X-Shopify-Shop-Api-Call-Limit": "39/40"}, {"ok": 1})])
status, headers, body, waited = call_with_backoff(lambda: next(answers), base=0.5, sleep=slept.append, jitter=lambda: 0.0)
assert status == 200 and body == {"ok": 1}, status
assert slept == [2.0, 1.0, 0.5], slept  # asked 2 s; then exponential (0.5 * 2); then a pause near the limit
try:
    call_with_backoff(lambda: (429, {}, None), attempts=3, sleep=lambda s: None)
    raise AssertionError("never gave up")
except RateLimited:
    pass
assert retry_after_seconds({"x-ratelimit-reset": "110"}, now=100) == 10
assert retry_after_seconds({"Retry-After": "Wed, 21 Oct 2015 07:28:00 GMT"}, now=1445412480 - 30) == 30
assert near_limit({"X-RateLimit-Remaining": "0"}) and not near_limit({"X-RateLimit-Remaining": "50"})
diff = contract_diff({"id": "number", "status": "string", "total": "string"},
                     {"id": 7, "status": "on-hold", "total": 18.5, "currency": "GBP"}, statuses={"pending", "processing"})
assert diff == ["type changed: total was string, now number", "new field: currency", "new status: on-hold"], diff
assert contract_diff({"id": "number"}, {"id": 1}) == []
warn = version_warnings({"X-Shopify-API-Version": "2025-01", "Sunset": "Sat, 1 Nov 2026 00:00:00 GMT"}, pinned="2025-10")
assert len(warn) == 2 and "expired" in warn[1], warn

print("platform: kept-service backoff, limits, contracts and versions; no email in the audit chain, forgotten people's references don't resolve; its audit chain verifies with optum audit; migrations need a way back; reverts are planned only for rows "
      "still as the audit left them; retention never plans regulated or platform tables")
