#!/usr/bin/env python3
"""The platform standards' drills on the running test company (docs/plans/phase3.md, "What we
can't see: filled by standards"): each standard proved by trying to break it.

    python3 testco/platform_drills.py all        # or: kill, idempotency, fencing, backup, migrations, audit, revert, retention

  kill         a process dies mid-write: nothing of the transaction lands (no partial record,
               no audit entry), and the audit chain is intact
  idempotency  the same payment event three times at once, then once more: one invoice, one
               completed order, one handled record; the duplicates told "in progress" or "done"
  fencing      a claim on a throwaway key, aged past its lease, taken over by a second worker: the
               first's late release frees nothing (a third is told busy), its finish is refused
               (ClaimLost), the second finishes and a duplicate gets its result; the key deleted after
  backup       back up, keep writing, restore into a scratch database: it equals the database as
               it was at the backup, table by table
  migrations   on a restored copy: every migration down to nothing and up again; the schema
               comes back identical
  audit        the service's audit table, exported, verifies with `optum audit verify`
  revert       a throwaway bulk edit of several handled_orders rows (one transaction, audited), then
               one of them reverted: only it changes back, every other row and table is as it was,
               the audit chain is intact; reverting a row changed since is refused, saying what changed
  retention    in a scratch copy of the database, rows aged past the declared retention
               (testco/owned/retention.json): a dry run deletes nothing, applying deletes exactly the
               old unregulated rows (audited by count and keys), regulated tables are untouched; the
               live database is unchanged throughout

Drills run as Optum's harness (requests carry X-Optum-Harness, so nothing is learned from them),
on throwaway records only: an order the drill places itself, scratch databases it drops after.
Run from the repo root with the test company up; $OPTUM or the newest build is used for `optum`.
"""
import concurrent.futures
import glob
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from load import HARNESS, Odoo, shop_api  # noqa: E402

COMPOSE = ["docker", "compose", "-f", os.path.join(HERE, "compose.yaml")]
OWNED = "http://127.0.0.1:7000/stripe-events"
TABLES = ["handled_orders", "platform_audit", "platform_idempotency", "platform_migrations"]
BACKUPS = os.path.join(HERE, "data", "platform", "backups")


def sh(*args, check=True):
    out = subprocess.run([*COMPOSE, *args], capture_output=True, text=True)
    if check and out.returncode:
        raise RuntimeError(f"{' '.join(args[:4])}...: {out.stderr.strip()[-400:]}")
    return out.stdout


def psql(sql, db="owned"):
    return sh("exec", "-T", "owned-db", "psql", "-U", "owned", "-d", db, "-At", "-c", sql).strip()


def digest(db="owned"):
    """Each table's row count and a hash of its rows: two databases with equal digests hold the same data."""
    return {t: psql(f"select count(*) || ' ' || md5(coalesce(string_agg(x::text, '|' order by x::text), '')) "
                    f"from {t} x", db) for t in TABLES}


def optum():
    if os.environ.get("OPTUM"):
        return os.environ["OPTUM"]
    found = [p for p in glob.glob(os.path.join(ROOT, "build", "*", "Core", "optum")) if os.access(p, os.X_OK)]
    return max(found, key=os.path.getmtime)


def audit_ok():
    path = os.path.join(HERE, "data", "platform", "owned-audit.jsonl")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    sh("exec", "-T", "owned", "python", "-m", "optum_platform", "export-audit", "--dsn", os.environ.get(
        "OWNED_DSN", "postgresql://owned:ownedTestPassword00@owned-db:5432/owned"), "-o", "/tmp/audit.jsonl")
    with open(path, "w") as f:
        f.write(sh("exec", "-T", "owned", "cat", "/tmp/audit.jsonl"))
    out = subprocess.run([optum(), "audit", "verify", path], capture_output=True, text=True)
    return out.returncode == 0, (out.stdout or out.stderr).strip()


# ------------------------------------------------------------------------------------- drills

def drill_kill():
    before = digest()
    code = ("import os, sys; sys.path.insert(0, '/platform'); from optum_platform import Platform\n"
            "p = Platform(os.environ['OWNED_DSN'], 'orders')\n"
            "with p.transaction('drill') as tx:\n"
            "    tx.execute(\"insert into handled_orders (order_id, charge) values ('drill-kill', 'ch_drill_kill')\")\n"
            "    tx.audit('drill_write', 'order drill-kill', before=None, after='written')\n"
            "    os._exit(1)  # the process dies before the transaction commits\n")
    sh("exec", "-T", "owned", "python", "-c", code, check=False)
    after = digest()
    ok_chain, chain = audit_ok()
    ok = before == after and psql("select count(*) from handled_orders where order_id = 'drill-kill'") == "0" and ok_chain
    return ok, ("nothing of the killed transaction landed; the audit chain is intact" if ok else
                f"database changed: {before} -> {after}; chain: {chain}")


def drill_idempotency():
    customer = shop_api("GET", "/customers?per_page=1")[0]
    product = shop_api("GET", "/products?per_page=1")[0]
    order = shop_api("POST", "/orders", {"customer_id": customer["id"], "status": "pending", "currency": "GBP",
                                          "billing": customer["billing"], "line_items": [{"product_id": product["id"], "quantity": 1}]})
    charge = f"ch_drill_{int(time.time())}"
    event = json.dumps({"type": "charge.succeeded", "data": {"object": {
        "id": charge, "amount": round(float(order["total"]) * 100), "metadata": {"order_id": str(order["id"])}}}}).encode()

    # The event goes where Stripe sends it now (data/stripe_endpoints): the owned service when it is
    # live, or, since stage 1's generated services took over, to them (and the owned one shadowing).
    try:
        owned_live = open(os.path.join(HERE, "data", "stage1", "mode")).read().strip() == "live"
    except OSError:
        owned_live = True
    ports = {"owned": 7000, "generated-orders": 7101, "generated-webhook": 7102, "generated-lifecycle": 7103}
    if owned_live:
        targets = [OWNED]
    else:
        targets = [f"http://127.0.0.1:{ports[u.split('//')[1].split('.')[0]]}/stripe-events"
                   for u in open(os.path.join(HERE, "data", "stripe_endpoints")).read().split() if u]

    def send_to(url):
        req = urllib.request.Request(url, event, {"Content-Type": "application/json", **HARNESS})
        try:
            return urllib.request.urlopen(req, timeout=120).status
        except urllib.error.HTTPError as e:
            return e.code

    def send(_):  # one delivery, to every endpoint (as Stripe does); its status is the worst answer
        return max(send_to(u) for u in targets)
    with concurrent.futures.ThreadPoolExecutor(3) as pool:
        at_once = sorted(pool.map(send, range(3)))
    later = send(0)
    odoo = Odoo()
    invoices = odoo("account.move", "search_read", [["ref", "=", f"order {order['id']}"], ["move_type", "=", "out_invoice"]],
                    fields=["state", "amount_total"])
    status = shop_api("GET", f"/orders/{order['id']}")["status"]
    if owned_live:
        handled = psql(f"select count(*) from handled_orders where order_id = '{order['id']}'")
        state = psql(f"select state from platform_idempotency where key = 'charge {charge}'")
        claims_ok, claims = handled == "1" and state == "done", f"{handled} handled record, claim {state}"
    else:  # each generated service claims the event once ('event <id>'), in its own database
        got = {db: psql(f"select state from platform_idempotency where key = 'event {charge}'", db)
               for db in ("gen_orders", "gen_webhook", "gen_lifecycle")}
        claims_ok = all(v in ("done", "") for v in got.values()) and "done" in got.values()
        claims = "claims " + ", ".join(f"{db} {v or 'none'}" for db, v in got.items()) + f" (sent to {len(targets)} endpoints)"
    ok = (len(invoices) == 1 and invoices[0]["state"] == "posted" and status == "completed" and claims_ok
          and at_once.count(200) >= 1 and set(at_once) <= {200, 409} and later == 200)
    return ok, (f"order {order['id']}: 3 deliveries at once answered {at_once}, a 4th later {later}; "
                f"{len(invoices)} invoice ({invoices[0]['state'] if invoices else '-'}), order {status}, {claims}")


def drill_fencing():
    code = ("import json, os, sys, time; sys.path.insert(0, '/platform'); from optum_platform import ClaimLost, Platform\n"
            "p = Platform(os.environ['OWNED_DSN'], 'orders')\n"
            "k = 'drill fencing %d' % time.time_ns()\n"
            "a = p.claim(k, 'drill-a')\n"
            "with p.transaction('drill') as tx:  # its holder 'hangs': the lease runs out\n"
            "    tx.execute(\"update platform_idempotency set started_at = now() - interval '1 hour' where key = %s\", (k,))\n"
            "b = p.claim(k, 'drill-b')\n"
            "a.release('drill: a late release')\n"
            "busy = p.claim(k, 'drill-c').busy\n"
            "try:\n    a.finish({'by': 'a'}); lost = False\nexcept ClaimLost:\n    lost = True\n"
            "b.finish({'by': 'b'})\n"
            "d = p.claim(k, 'drill-d')\n"
            "with p.transaction('drill') as tx:\n"
            "    tx.execute('delete from platform_idempotency where key = %s', (k,))\n"
            "print(json.dumps([a.generation, b.generation, busy, lost, d.done, d.result]))\n")
    out = sh("exec", "-T", "owned", "python", "-c", code, check=False)
    try:
        ga, gb, busy, lost, done, result = json.loads(out.strip().splitlines()[-1])
    except (ValueError, IndexError):
        return False, f"the drill didn't run: {out[-300:]}"
    ok = gb == ga + 1 and busy and lost and done and result == {"by": "b"}
    return ok, (f"generations {ga} then {gb}; the first's late release freed nothing (busy: {busy}); its finish refused: {lost}; "
                f"a duplicate got {result}")


def drill_backup():
    os.makedirs(BACKUPS, exist_ok=True)
    stamp = time.strftime("%Y%m%dT%H%M%S")
    sh("exec", "-T", "owned-db", "pg_dump", "-U", "owned", "-d", "owned", "-Fc", "-f", f"/tmp/owned-{stamp}.dump")
    at_backup = digest()
    # Keep writing after the backup: the restore must give the database as it was, not as it is.
    code = ("import os, sys; sys.path.insert(0, '/platform'); from optum_platform import Platform\n"
            "p = Platform(os.environ['OWNED_DSN'], 'orders')\n"
            "with p.transaction('drill') as tx:\n"
            "    tx.audit('drill_after_backup', 'backup drill', before=None, after='a write after the backup')\n")
    sh("exec", "-T", "owned", "python", "-c", code)
    now = digest()
    psql("drop database if exists owned_restore", "postgres")
    psql("create database owned_restore", "postgres")
    sh("exec", "-T", "owned-db", "pg_restore", "-U", "owned", "-d", "owned_restore", f"/tmp/owned-{stamp}.dump")
    restored = digest("owned_restore")
    psql("drop database owned_restore", "postgres")
    with open(os.path.join(BACKUPS, f"owned-{stamp}.dump"), "wb") as f:
        f.write(subprocess.run([*COMPOSE, "exec", "-T", "owned-db", "cat", f"/tmp/owned-{stamp}.dump"],
                               capture_output=True).stdout)
    ok = restored == at_backup and now != at_backup
    return ok, ("restored = the database at the backup, table by table (and not the later state); "
                f"backup kept as data/platform/backups/owned-{stamp}.dump" if ok else
                f"restored {restored} vs at backup {at_backup}")


def drill_migrations():
    sh("exec", "-T", "owned-db", "pg_dump", "-U", "owned", "-d", "owned", "-Fc", "-f", "/tmp/owned-mig.dump")
    psql("drop database if exists owned_migrate", "postgres")
    psql("create database owned_migrate", "postgres")
    sh("exec", "-T", "owned-db", "pg_restore", "-U", "owned", "-d", "owned_migrate", "/tmp/owned-mig.dump")
    def schema():
        # pg_dump writes a random token on its \restrict / \unrestrict lines (a safeguard against
        # replaying a dump); two dumps of one database differ only there, so those lines are left out.
        dump = sh("exec", "-T", "owned-db", "pg_dump", "-U", "owned", "-d", "owned_migrate", "--schema-only")
        return "\n".join(line for line in dump.splitlines() if not line.startswith(("\\restrict", "\\unrestrict")))
    before = schema()
    dsn = "postgresql://owned:ownedTestPassword00@owned-db:5432/owned_migrate"
    down = sh("exec", "-T", "owned", "python", "-m", "optum_platform", "migrate", "--dsn", dsn, "--service", "orders",
              "--migrations", "/owned/migrations", "--to", "0").strip()
    empty = psql("select count(*) from information_schema.tables where table_name = 'handled_orders'", "owned_migrate")
    up = sh("exec", "-T", "owned", "python", "-m", "optum_platform", "migrate", "--dsn", dsn, "--service", "orders",
            "--migrations", "/owned/migrations").strip()
    after = schema()
    psql("drop database owned_migrate", "postgres")
    ok = down == "0" and empty == "0" and before == after and up != "0"
    return ok, (f"down to version {down} (the service's tables gone), up to {up}: the schema is identical" if ok else
                f"down {down}, tables left {empty}, up {up}, schema same: {before == after}")


def drill_audit():
    return audit_ok()


PRELUDE = ("import os, sys, json; sys.path.insert(0, '/platform')\n"
           "from optum_platform import Platform, Refused\n")


def in_owned(code, dsn=None):
    """Run python inside the owned container (it has psycopg and the platform), against `dsn`
    (default: the live database); what it prints last, as JSON, is returned."""
    pre = PRELUDE + f"p = Platform({dsn!r} or os.environ['OWNED_DSN'], 'orders')\n"
    return json.loads(sh("exec", "-T", "owned", "python", "-c", pre + code).strip().splitlines()[-1])


def drill_revert():
    seqs = in_owned('''
rows = {f"drill-rev-{i}": f"ch_old_{i}" for i in (1, 2, 3, 4)}
with p.transaction("drill") as tx:  # four throwaway rows
    for o, c in rows.items():
        tx.execute("insert into handled_orders (order_id, charge, invoice, total) values (%s, %s, 1, 10)", (o, c))
        tx.audit("drill_row", o, before=None, after={"charge": c, "invoice": 1, "total": 10},
                 table="handled_orders", key={"order_id": o})
seqs = {}
with p.transaction("drill") as tx:  # the bulk edit: all four in one transaction, each audited
    for o, c in rows.items():
        tx.execute("update handled_orders set charge = %s where order_id = %s", ("ch_bulk_" + o[-1], o))
        seqs[o] = tx.audit("drill_bulk_edit", o, before={"charge": c}, after={"charge": "ch_bulk_" + o[-1]},
                           table="handled_orders", key={"order_id": o})["seq"]
print(json.dumps(seqs))
''')

    def snap():
        d = digest()
        return {"others": psql("select count(*) || ' ' || md5(coalesce(string_agg(x::text, '|' order by x::text), '')) "
                               "from handled_orders x where order_id <> 'drill-rev-2'"),
                "row2": psql("select charge from handled_orders where order_id = 'drill-rev-2'"),
                "idem": d["platform_idempotency"], "mig": d["platform_migrations"],
                "audit_count": int(psql("select count(*) from platform_audit")),
                "audit_prefix": psql("select md5(string_agg(x::text, '|' order by seq)) from platform_audit x "
                                     f"where seq <= {max(seqs.values())}")}
    before = snap()
    rev = in_owned(f'print(json.dumps(p.revert({seqs["drill-rev-2"]}, "drill", "wrong charge")))')
    after = snap()
    only_it = (before["row2"] == "ch_bulk_2" and after["row2"] == "ch_old_2" and before["others"] == after["others"]
               and before["idem"] == after["idem"] and before["mig"] == after["mig"]
               and before["audit_prefix"] == after["audit_prefix"] and rev["detail"]["reverts"] == seqs["drill-rev-2"]
               and after["audit_count"] == before["audit_count"] + 1)
    # A row changed since is refused: edit row 3 again, then try to revert the bulk edit of it.
    refused = in_owned('''
with p.transaction("someone") as tx:
    tx.execute("update handled_orders set charge = 'ch_later' where order_id = 'drill-rev-3'")
    tx.audit("drill_later_edit", "drill-rev-3", before={"charge": "ch_bulk_3"}, after={"charge": "ch_later"},
             table="handled_orders", key={"order_id": "drill-rev-3"})
try:
    p.revert(%d, "drill", "should be refused")
    print(json.dumps("reverted"))
except Refused as e:
    print(json.dumps(str(e)))
''' % seqs["drill-rev-3"])
    row3 = psql("select charge from handled_orders where order_id = 'drill-rev-3'")
    in_owned('''
with p.transaction("drill") as tx:  # clean up the throwaway rows (audited deletes)
    for i in (1, 2, 3, 4):
        o = f"drill-rev-{i}"
        row = tx.execute("select charge from handled_orders where order_id = %s", (o,)).fetchone()
        tx.execute("delete from handled_orders where order_id = %s", (o,))
        tx.audit("drill_cleanup", o, before={"charge": row[0]}, after=None, table="handled_orders", key={"order_id": o})
print(json.dumps(1))
''')
    ok_chain, chain = audit_ok()
    left = psql("select count(*) from handled_orders where order_id like 'drill-rev-%'")
    ok = only_it and "changed since" in refused and "ch_later" in refused and row3 == "ch_later" and ok_chain and left == "0"
    return ok, (f"4 rows bulk-edited in one transaction; reverting 1 (seq {seqs['drill-rev-2']}) put only it back "
                "(other rows, other tables and earlier audit entries unchanged by digest; one revert entry added); "
                f"reverting a row edited since was refused ({refused[:100]}...); chain intact" if ok else
                f"only_it={only_it} before={before} after={after} refused={refused!r} row3={row3} chain={chain} left={left}")


def drill_retention():
    live = digest()
    stamp = time.strftime("%Y%m%dT%H%M%S")
    sh("exec", "-T", "owned-db", "pg_dump", "-U", "owned", "-d", "owned", "-Fc", "-f", f"/tmp/owned-ret-{stamp}.dump")
    sc = "owned_retention"
    psql(f"drop database if exists {sc}", "postgres")
    psql(f"create database {sc}", "postgres")
    try:
        sh("exec", "-T", "owned-db", "pg_restore", "-U", "owned", "-d", sc, f"/tmp/owned-ret-{stamp}.dump")
        # Age rows in the scratch copy: 3 past the period (730 days), 2 within it; a scratch regulated
        # table holds old rows that must survive.
        psql("create table drill_tax_documents (doc_id text primary key, issued_at timestamptz not null, body text)", sc)
        psql("insert into drill_tax_documents select 'tax-' || i, now() - interval '3000 days', 'invoice body ' || i "
             "from generate_series(1, 3) i", sc)
        psql("insert into handled_orders (order_id, charge, handled_at) values "
             "('drill-old-1', 'ch_o1', now() - interval '800 days'), ('drill-old-2', 'ch_o2', now() - interval '1500 days'), "
             "('drill-old-3', 'ch_o3', now() - interval '731 days'), "
             "('drill-new-1', 'ch_n1', now() - interval '729 days'), ('drill-new-2', 'ch_n2', now() - interval '3 days')", sc)

        def snap():
            return {"kept": psql("select count(*) || ' ' || md5(string_agg(x::text, '|' order by x::text)) from handled_orders x "
                                 "where order_id not like 'drill-old-%'", sc),
                    "tax": psql("select count(*) || ' ' || md5(string_agg(x::text, '|' order by x::text)) from drill_tax_documents x", sc),
                    "all": psql("select count(*) || ' ' || md5(string_agg(x::text, '|' order by x::text)) from handled_orders x", sc),
                    "audit": int(psql("select count(*) from platform_audit", sc))}
        expect_old = sorted(psql("select order_id from handled_orders where handled_at < now() - interval '730 days'", sc).split())
        start = snap()
        dsn = "postgresql://owned:ownedTestPassword00@owned-db:5432/" + sc
        code = '''
policy = json.load(open("/owned/retention.json"))
policy["drill_tax_documents"] = {"keep_days": 30, "date_column": "issued_at", "regulated": True}  # old, but regulated
print(json.dumps(p.apply_retention(policy, "drill", dry_run=%s)))
'''
        dry = in_owned(code % "True", dsn)
        after_dry = snap()
        done = in_owned(code % "False", dsn)
        end = snap()
        deleted = sorted(k["order_id"] for k in done["handled_orders"]["keys"])
        remaining_old = psql("select count(*) from handled_orders where handled_at < now() - interval '730 days'", sc)
        entry = json.loads(psql("select detail from platform_audit where action = 'retention_delete' order by seq desc limit 1", sc))
        no_content = not any(v in json.dumps(entry) for v in ("ch_o1", "ch_o2", "ch_o3"))
        path = os.path.join(HERE, "data", "platform", "owned-retention-audit.jsonl")
        sh("exec", "-T", "owned", "python", "-m", "optum_platform", "export-audit", "--dsn", dsn, "-o", "/tmp/ret-audit.jsonl")
        with open(path, "w") as f:
            f.write(sh("exec", "-T", "owned", "cat", "/tmp/ret-audit.jsonl"))
        chain = subprocess.run([optum(), "audit", "verify", path], capture_output=True, text=True).returncode == 0
        ok = (sorted(k["order_id"] for k in dry["handled_orders"]["keys"]) == expect_old == deleted and len(deleted) >= 3
              and start == after_dry and "drill_tax_documents" not in done
              and start["tax"] == end["tax"] and start["kept"] == end["kept"] and remaining_old == "0"
              and end["audit"] == start["audit"] + 1 and entry["count"] == len(deleted)
              and entry["keys"] == [{"order_id": o} for o in deleted] and no_content and chain and digest() == live)
        return ok, (f"scratch copy: the dry run found {len(dry['handled_orders']['keys'])} old rows and deleted nothing; applying deleted "
                    f"exactly those ({', '.join(deleted)}), kept the recent ones, left the regulated table (3 old rows) byte for byte; "
                    "audited by count and keys only; chain intact; the live database unchanged" if ok else
                    f"dry {dry} done {done} expect {expect_old} start {start} after_dry {after_dry} end {end} "
                    f"remaining_old {remaining_old} entry {entry} chain {chain} live same {digest() == live}")
    finally:
        psql(f"drop database if exists {sc}", "postgres")


DRILLS = {"kill": drill_kill, "idempotency": drill_idempotency, "fencing": drill_fencing, "backup": drill_backup,
          "migrations": drill_migrations, "audit": drill_audit, "revert": drill_revert, "retention": drill_retention}


def main():
    which = sys.argv[1:] or ["all"]
    names = list(DRILLS) if which == ["all"] else which
    failed = 0
    for n in names:
        try:
            ok, detail = DRILLS[n]()
        except Exception as e:  # a drill that can't run is a failed drill
            ok, detail = False, f"{type(e).__name__}: {e}"
        failed += not ok
        print(f"{'ok  ' if ok else 'FAIL'}  {n:12} {detail}")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
