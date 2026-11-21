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
    p.revert(seq, "ana", "wrong total")           # undo one audited change to a row (if the row is still as it left it)
    p.apply_retention("retention.json", "ana", dry_run=True)   # what the declared retention would delete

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
import psycopg.sql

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


class Refused(Exception):
    """A revert or retention the platform won't do; the message says why."""


def _ident(name):
    if not re.fullmatch(r"[a-z_][a-z0-9_]*", name or ""):
        raise Refused(f"{name!r} is not a plain table or column name")
    return psycopg.sql.Identifier(name)


def revert_plan(entry, current):
    """What reverting an audited row change takes, or why it must be refused. `entry` is the audit
    entry ({"detail": {"table", "key", "before", "after"}}), `current` the row now (a dict of its
    columns, or None if absent). Returns ("update", {cols}), ("insert", {cols}) or ("delete", None).
    A row that no longer equals what the audit says the change left is not touched: someone changed
    it since, and putting `before` back would undo their change too."""
    d = entry["detail"]
    if not d.get("table") or not d.get("key"):
        raise Refused(f"seq {entry['seq']} ({entry['action']}) records no table and key: not a row change")
    before, after = d.get("before"), d.get("after")
    if after is None:
        if current is not None:
            raise Refused(f"the row {d['key']} of {d['table']} exists again; seq {entry['seq']} deleted it")
    else:
        if current is None:
            raise Refused(f"the row {d['key']} of {d['table']} is gone; seq {entry['seq']} left it as {after}")
        changed = {c: (v, current.get(c)) for c, v in after.items() if current.get(c) != v}
        if changed:
            what = "; ".join(f"{c}: the audit says {a!r}, now {n!r}" for c, (a, n) in changed.items())
            raise Refused(f"the row {d['key']} of {d['table']} changed since seq {entry['seq']} ({what}); not reverted")
    if before is None:
        return "delete", None
    return ("insert" if current is None else "update"), before


def retention_plan(policy, now=None):
    """{table: cutoff} for the tables retention may delete from: declared, not regulated, with a
    period. Regulated tables (tax documents, kept the legal period and never altered) and the
    platform's own tables never appear."""
    now = now or datetime.datetime.now(datetime.timezone.utc)
    plan = {}
    for table, rule in policy.items():
        if table.startswith("_"):  # "_comment" and the like
            continue
        if table.startswith("platform_"):
            raise Refused(f"{table}: the platform's own tables are never deleted from by retention")
        if rule.get("regulated"):
            continue
        if not isinstance(rule.get("keep_days"), int) or rule["keep_days"] < 0 or not rule.get("date_column"):
            raise Refused(f"{table}: needs keep_days (days) and date_column, or regulated: true")
        plan[table] = now - datetime.timedelta(days=rule["keep_days"])
    return plan


class Tx:
    def __init__(self, conn, actor):
        self.conn, self.actor = conn, actor

    def execute(self, sql, params=None):
        return self.conn.execute(sql, params)

    def audit(self, action, subject, before=None, after=None, table=None, key=None, **extra):
        """An append-only, hash-chained audit entry, written in this transaction: it exists if and
        only if the change does. For a change to one row of a service table pass `table` and `key`
        ({primary key column: value}) with before/after as {column: value} of the columns changed
        (None for a row that didn't exist / no longer does): Platform.revert can then undo it."""
        if table:
            extra = {"table": table, "key": key, **extra}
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

    # ------------------------------------------------------------------ revert
    def revert(self, seq, actor, reason):
        """Undo the audited change `seq` to one row: the row goes back to `before`, in one
        transaction that also audits the revert (its detail names the reverted seq). Refused, with
        what changed, if the row is no longer as that change left it. Returns the revert's entry."""
        with self.transaction(actor) as tx:
            row = tx.execute("select seq, action, subject, detail from platform_audit where seq = %s", (seq,)).fetchone()
            if not row:
                raise Refused(f"no audit entry {seq}")
            entry = {"seq": row[0], "action": row[1], "subject": row[2], "detail": row[3]}
            d = entry["detail"]
            if not d.get("table") or not d.get("key"):
                revert_plan(entry, None)  # raises with the reason
            table, key = _ident(d["table"]), d["key"]
            where = psycopg.sql.SQL(" and ").join(psycopg.sql.SQL("{} = %s").format(_ident(c)) for c in key)
            found = tx.execute(psycopg.sql.SQL("select to_jsonb(t) from {} t where {} for update").format(table, where),
                               list(key.values())).fetchone()
            way, cols = revert_plan(entry, found[0] if found else None)
            if way == "delete":
                tx.execute(psycopg.sql.SQL("delete from {} where {}").format(table, where), list(key.values()))
            elif way == "update":
                sets = psycopg.sql.SQL(", ").join(psycopg.sql.SQL("{} = %s").format(_ident(c)) for c in cols)
                tx.execute(psycopg.sql.SQL("update {} set {} where {}").format(table, sets, where),
                           list(cols.values()) + list(key.values()))
            else:
                names = {**key, **cols}
                tx.execute(psycopg.sql.SQL("insert into {} ({}) values ({})").format(
                    table, psycopg.sql.SQL(", ").join(_ident(c) for c in names),
                    psycopg.sql.SQL(", ").join(psycopg.sql.Placeholder() for _ in names)), list(names.values()))
            return tx.audit("revert", entry["subject"], before=d["after"], after=d["before"], table=d["table"],
                            key=key, reverts=seq, reason=reason)

    # ------------------------------------------------------------------ retention
    def apply_retention(self, policy, actor, dry_run=True):
        """Delete rows older than their table's retention period. `policy` is a dict or the path of
        a JSON file: {table: {"keep_days": N, "date_column": col, "regulated": bool}}. Regulated
        tables are never touched. One transaction; each table's deletion is audited with the count
        and the rows' keys, never their content. dry_run (the default) deletes and audits nothing.
        Returns {table: {"count", "keys"}} (what was, or with dry_run would be, deleted)."""
        if isinstance(policy, (str, os.PathLike)):
            policy = json.load(open(policy))
        plan = retention_plan(policy)
        report = {}
        with self.transaction(actor) as tx:
            for table, cutoff in plan.items():
                if not tx.execute("select to_regclass(%s)", (table,)).fetchone()[0]:
                    report[table] = {"count": 0, "keys": [], "note": "no such table"}
                    continue
                pk = [r[0] for r in tx.execute(
                    "select a.attname from pg_index i join pg_attribute a on a.attrelid = i.indrelid and a.attnum = any(i.indkey) "
                    "where i.indrelid = %s::regclass and i.indisprimary order by a.attnum", (table,))]
                if not pk:
                    raise Refused(f"{table}: no primary key to name the deleted rows by")
                cols = psycopg.sql.SQL(", ").join(_ident(c) for c in pk)
                col = _ident(policy[table]["date_column"])
                if dry_run:
                    q = psycopg.sql.SQL("select {} from {} where {} < %s").format(cols, _ident(table), col)
                else:
                    q = psycopg.sql.SQL("delete from {} where {} < %s returning {}").format(_ident(table), col, cols)
                keys = [dict(zip(pk, r)) for r in tx.execute(q, (cutoff,))]
                keys = sorted(json.loads(json.dumps(keys, default=str)), key=lambda k: [str(v) for v in k.values()])
                report[table] = {"count": len(keys), "keys": keys}
                if keys and not dry_run:
                    tx.audit("retention_delete", f"{table} older than {policy[table]['keep_days']} days",
                             before={"rows": len(keys)}, after={"rows": 0}, count=len(keys), keys=keys,
                             table_name=table, cutoff=cutoff.strftime("%Y-%m-%dT%H:%M:%SZ"))
        return report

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
