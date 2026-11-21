"""The platform standards every service Optum builds runs on (docs/plans/phase3.md, "What we can't
see: filled by standards"). What a spec can't show (how data is stored, what happens to a retried
call, what changed and who changed it, how the schema moves) is filled the same way for every
service, and each standard is proved by a drill (testco/platform_drills.py).

    from optum_platform import Platform
    p = Platform(dsn, service="orders", migrations="/owned/migrations")
    p.migrate()                                   # versioned schema, up (and down: p.migrate(0))
    with p.transaction("orders-service") as tx:   # every write a transaction...
        tx.execute("insert into ...")
        tx.audit("invoice_posted", "order 41", before=None, after={...})   # ...audited in the same one
    claim = p.claim("charge ch_123", "orders-service")   # idempotency for effects outside the database
    if claim.done:            # this event was handled: answer with what happened then
        ...
    elif claim.busy:          # a duplicate is being handled right now: ask the sender to retry
        ...
    else:
        ...do the work (each external effect checks first)...
        claim.finish({"invoice": 7})

The audit table is hash-chained in the same format as `optum audit` (each entry's hash covers the
one before), so `export_audit` writes a file that `optum audit verify` checks.

Storage is Postgres (psycopg 3); the service's own database, written only in transactions.
"""
import contextlib
import datetime
import hashlib
import json
import os
import re

import psycopg

PLATFORM_SCHEMA = """
create table if not exists platform_migrations (version integer primary key, name text not null,
                                                applied_at timestamptz not null default now());
create table if not exists platform_audit (
  seq bigint primary key, at text not null, actor text not null, action text not null,
  subject text not null, detail jsonb not null, prev text not null, hash text not null);
create table if not exists platform_idempotency (
  key text primary key, state text not null check (state in ('started', 'done')),
  started_at timestamptz not null default now(), finished_at timestamptz, result jsonb);
"""
LEASE_SECONDS = 120  # a claim left 'started' this long (its holder died) may be taken over


def _now():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def entry_hash(entry):
    """The hash `optum audit` uses: SHA-256 of prev + the entry without its hash (keys sorted,
    compact, UTF-8), so the platform's audit and optum's agree."""
    body = {k: v for k, v in entry.items() if k != "hash"}
    text = entry.get("prev", "") + json.dumps(body, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    return hashlib.sha256(text.encode()).hexdigest()


def migration_files(folder):
    """{version: {"name", "up", "down"}} from NNNN_name.up.sql / .down.sql; every migration must
    have both (a change that can't be undone isn't allowed)."""
    found = {}
    for f in sorted(os.listdir(folder)) if folder else []:
        m = re.match(r"^(\d+)_(.+)\.(up|down)\.sql$", f)
        if m:
            found.setdefault(int(m.group(1)), {"name": m.group(2)})[m.group(3)] = os.path.join(folder, f)
    for v, files in found.items():
        if "up" not in files or "down" not in files:
            raise ValueError(f"migration {v} needs both an up and a down file (every change reversible)")
    return dict(sorted(found.items()))


class Tx:
    def __init__(self, conn, actor):
        self.conn, self.actor = conn, actor

    def execute(self, sql, params=None):
        return self.conn.execute(sql, params)

    def audit(self, action, subject, before=None, after=None, **extra):
        """An append-only, hash-chained audit entry, written in this transaction: it exists if and
        only if the change does."""
        self.conn.execute("lock table platform_audit in share row exclusive mode")  # one writer at a time
        last = self.conn.execute("select seq, hash from platform_audit order by seq desc limit 1").fetchone()
        entry = {"seq": (last[0] + 1) if last else 1, "at": _now(), "actor": self.actor, "action": action,
                 "subject": subject, "detail": {"before": before, "after": after, **extra},
                 "prev": last[1] if last else ""}
        entry["hash"] = entry_hash(entry)
        self.conn.execute("insert into platform_audit (seq, at, actor, action, subject, detail, prev, hash) "
                          "values (%s, %s, %s, %s, %s, %s, %s, %s)",
                          (entry["seq"], entry["at"], entry["actor"], entry["action"], entry["subject"],
                           json.dumps(entry["detail"]), entry["prev"], entry["hash"]))
        return entry


class Claim:
    def __init__(self, platform, key, actor, state, result=None):
        self.platform, self.key, self.actor = platform, key, actor
        self.mine = state == "mine"
        self.busy = state == "busy"
        self.done = state == "done"
        self.result = result

    def finish(self, result):
        """The work is done: later duplicates get this result instead of doing it again."""
        with self.platform.transaction(self.actor) as tx:
            tx.execute("update platform_idempotency set state = 'done', finished_at = now(), result = %s where key = %s",
                       (json.dumps(result), self.key))
            tx.audit("idempotent_done", self.key, before="started", after="done", result=result)


    def release(self, reason):
        """The work failed: free the key so the sender's retry can do it (each effect checks first)."""
        with self.platform.transaction(self.actor) as tx:
            tx.execute("delete from platform_idempotency where key = %s and state = 'started'", (self.key,))
            tx.audit("idempotent_release", self.key, before="started", after=None, reason=reason)


class Platform:
    def __init__(self, dsn, service, migrations=None):
        self.dsn, self.service, self.migrations = dsn, service, migrations
        with self.connect() as conn:
            conn.execute(PLATFORM_SCHEMA)

    def connect(self):
        return psycopg.connect(self.dsn)

    @contextlib.contextmanager
    def transaction(self, actor):
        """Every write in a transaction: all of it lands, or none of it does."""
        with self.connect() as conn:
            with conn.transaction():
                yield Tx(conn, actor)

    # ------------------------------------------------------------------ idempotency
    def claim(self, key, actor):
        """Claim `key` for doing its work once. mine: do it, then finish(); busy: another worker is
        doing it now (tell the sender to retry); done: it was done (result is what happened)."""
        with self.transaction(actor) as tx:
            got = tx.execute("insert into platform_idempotency (key, state) values (%s, 'started') "
                             "on conflict (key) do nothing returning key", (key,)).fetchone()
            if got:
                tx.audit("idempotent_claim", key, before=None, after="started")
                return Claim(self, key, actor, "mine")
            state, result, stale = tx.execute(
                "select state, result, started_at < now() - make_interval(secs => %s) from platform_idempotency "
                "where key = %s for update", (LEASE_SECONDS, key)).fetchone()
            if state == "done":
                return Claim(self, key, actor, "done", result)
            if stale:  # its holder died mid-work: take it over (each effect checks first, so redoing is safe)
                tx.execute("update platform_idempotency set started_at = now() where key = %s", (key,))
                tx.audit("idempotent_takeover", key, before="started (stale)", after="started")
                return Claim(self, key, actor, "mine")
            return Claim(self, key, actor, "busy")

    # ------------------------------------------------------------------ migrations
    def _migration_files(self):
        return migration_files(self.migrations)

    def schema_version(self):
        with self.connect() as conn:
            row = conn.execute("select max(version) from platform_migrations").fetchone()
        return row[0] or 0

    def migrate(self, target=None, actor="platform"):
        """Up to `target` (default: the latest) or down to it, one transaction per step."""
        files = self._migration_files()
        target = max(files) if target is None and files else (target or 0)
        current = self.schema_version()
        steps = []
        if target > current:
            steps = [(v, "up") for v in files if current < v <= target]
        elif target < current:
            steps = [(v, "down") for v in sorted(files, reverse=True) if target < v <= current]
        for v, way in steps:
            with self.transaction(actor) as tx:
                tx.execute(open(files[v][way]).read())
                if way == "up":
                    tx.execute("insert into platform_migrations (version, name) values (%s, %s)", (v, files[v]["name"]))
                else:
                    tx.execute("delete from platform_migrations where version = %s", (v,))
                tx.audit("migrate_" + way, f"{self.service} schema", before=v - 1 if way == "up" else v,
                         after=v if way == "up" else v - 1, migration=files[v]["name"])
        return self.schema_version()

    # ------------------------------------------------------------------ audit export
    def export_audit(self, path):
        """The audit table as JSON lines in optum audit's format (optum audit verify checks it)."""
        with self.connect() as conn, open(path, "w", encoding="utf-8") as f:
            for seq, at, actor, action, subject, detail, prev, h in conn.execute(
                    "select seq, at, actor, action, subject, detail, prev, hash from platform_audit order by seq"):
                f.write(json.dumps({"seq": seq, "at": at, "actor": actor, "action": action, "subject": subject,
                                    "detail": detail, "prev": prev, "hash": h}, ensure_ascii=False) + "\n")


def main():
    """python -m optum_platform migrate --dsn DSN --migrations DIR [--to N] | export-audit --dsn DSN -o FILE"""
    import argparse
    ap = argparse.ArgumentParser(prog="optum_platform")
    ap.add_argument("command", choices=["migrate", "version", "export-audit"])
    ap.add_argument("--dsn", required=True)
    ap.add_argument("--service", default="service")
    ap.add_argument("--migrations")
    ap.add_argument("--to", type=int)
    ap.add_argument("-o", "--out")
    a = ap.parse_args()
    p = Platform(a.dsn, a.service, a.migrations)
    if a.command == "migrate":
        print(p.migrate(a.to))
    elif a.command == "version":
        print(p.schema_version())
    else:
        p.export_audit(a.out)
        print(a.out)
