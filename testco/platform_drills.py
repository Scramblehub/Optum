#!/usr/bin/env python3
"""The platform standards' drills on the running test company (docs/plans/phase3.md, "What we
can't see: filled by standards"): each standard proved by trying to break it.

    python3 testco/platform_drills.py all        # or: kill, idempotency, backup, migrations, audit

  kill         a process dies mid-write: nothing of the transaction lands (no partial record,
               no audit entry), and the audit chain is intact
  idempotency  the same payment event three times at once, then once more: one invoice, one
               completed order, one handled record; the duplicates told "in progress" or "done"
  backup       back up, keep writing, restore into a scratch database: it equals the database as
               it was at the backup, table by table
  migrations   on a restored copy: every migration down to nothing and up again; the schema
               comes back identical
  audit        the service's audit table, exported, verifies with `optum audit verify`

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

    def send(_):
        req = urllib.request.Request(OWNED, event, {"Content-Type": "application/json", **HARNESS})
        try:
            return urllib.request.urlopen(req, timeout=120).status
        except urllib.error.HTTPError as e:
            return e.code
    with concurrent.futures.ThreadPoolExecutor(3) as pool:
        at_once = sorted(pool.map(send, range(3)))
    later = send(0)
    odoo = Odoo()
    invoices = odoo("account.move", "search_read", [["ref", "=", f"order {order['id']}"], ["move_type", "=", "out_invoice"]],
                    fields=["state", "amount_total"])
    status = shop_api("GET", f"/orders/{order['id']}")["status"]
    handled = psql(f"select count(*) from handled_orders where order_id = '{order['id']}'")
    state = psql(f"select state from platform_idempotency where key = 'charge {charge}'")
    ok = (len(invoices) == 1 and invoices[0]["state"] == "posted" and status == "completed" and handled == "1"
          and state == "done" and at_once.count(200) >= 1 and set(at_once) <= {200, 409} and later == 200)
    return ok, (f"order {order['id']}: 3 deliveries at once answered {at_once}, a 4th later {later}; "
                f"{len(invoices)} invoice ({invoices[0]['state'] if invoices else '-'}), order {status}, "
                f"{handled} handled record, claim {state}")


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


DRILLS = {"kill": drill_kill, "idempotency": drill_idempotency, "backup": drill_backup,
          "migrations": drill_migrations, "audit": drill_audit}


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
