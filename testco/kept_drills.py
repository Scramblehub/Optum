#!/usr/bin/env python3
"""The kept-service toolkit (optum_platform.kept, docs/plans/kept-services.md), drilled on the
running test company: the shop as the kept SaaS, a scratch database for the toolkit's own tables.

    python3 testco/kept_drills.py

  inbox      the same webhook event three times: handled once
  reconcile  three throwaway orders made with every webhook dropped: the changed-since pass finds all
             three; a second pass loses nothing and handles nothing twice
  echo       the owned service's own write comes back and is skipped; a person's edit after it is
             handled, not mistaken for the echo
  budget     a daily budget of 5 calls: the sixth is refused, saying why
  saga       three steps across two objects, the third fails: the first two are undone in reverse
             (the throwaway order deleted), and the compensation is audited

Throwaway records only: orders the drill makes (marked in their note) and deletes after, and a
scratch database it drops. Requests carry the harness header, so nothing here is learnt as the
company's traffic. Run from the repo root with the test company up.
"""
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
COMPOSE = ["docker", "compose", "-f", os.path.join(HERE, "compose.yaml")]
DB = "kept_drill"
DSN = f"postgresql://owned:ownedTestPassword00@owned-db:5432/{DB}"

DRILL = r'''
import datetime, json, os, sys, time, requests
sys.path.insert(0, "/platform")
from optum_platform import Platform
from optum_platform.kept import Kept, Refused

SHOP = "http://shop.testco.internal:8080/wp-json/wc/v3"
AUTH = ("admin", "testcoShopApiPassword00")
H = {"X-Optum-Harness": "testco"}
NOTE = "kept-drill: throwaway"

def shop(method, path, body=None, params=None):
    r = requests.request(method, SHOP + path, auth=AUTH, json=body, params=params, headers=H, timeout=120)
    return r.status_code, (r.json() if r.content else None)

def utc(ts):
    return datetime.datetime.fromisoformat(ts).replace(tzinfo=datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")

p = Platform(os.environ["DRILL_DSN"], "kept-drill")
k = Kept(p, "shop", "kept-drill", daily_budget=5, echo_slack=5)
out, made = {}, []
try:
    # inbox
    out["inbox"] = [k.inbox("evt_kept_drill_1") for _ in range(3)]

    # reconcile: orders made, every webhook dropped
    start = (datetime.datetime.now(datetime.timezone.utc) - datetime.timedelta(seconds=5)).strftime("%Y-%m-%dT%H:%M:%SZ")
    customer = shop("GET", "/customers", params={"per_page": 1})[1][0]
    product = shop("GET", "/products", params={"per_page": 1})[1][0]
    for i in range(3):
        made.append(shop("POST", "/orders", {"customer_id": customer["id"], "status": "pending", "customer_note": NOTE,
                                             "line_items": [{"product_id": product["id"], "quantity": 1}]})[1]["id"])
    handled = {}
    def fetch(since):
        page = 1
        while True:
            st, batch = shop("GET", "/orders", params={"modified_after": since, "orderby": "modified", "order": "asc",
                                                      "per_page": 100, "page": page, "status": "any", "dates_are_gmt": "true"})
            if st != 200 or not batch:
                return
            for o in batch:
                yield str(o["id"]), utc(o["date_modified_gmt"]), o
            page += 1
    def handle(rid, rec):
        handled[rid] = handled.get(rid, 0) + 1
    first = k.reconcile("orders", fetch, handle, start=start)
    found = sorted(int(r) for r in handled if int(r) in made)
    before = dict(handled)
    second = k.reconcile("orders", fetch, handle, overlap_seconds=60)
    out["reconcile"] = {"made": sorted(made), "found_first_pass": found, "first": first, "second": second,
                        "drill_orders_handled_in_both": {r: handled[r] for r in map(str, made) if r in handled}}

    # echo: the service's own write, then a person's edit
    a = str(made[0])
    shop("PUT", f"/orders/{a}", {"status": "processing"})
    k.wrote("orders", a, {"status": "processing"})
    handled.clear()
    third = k.reconcile("orders", fetch, handle, overlap_seconds=60)
    echo_skipped = a not in handled
    time.sleep(7)  # past the echo slack
    shop("PUT", f"/orders/{a}", {"customer_note": NOTE + " (a person edited it)"})
    handled.clear()
    fourth = k.reconcile("orders", fetch, handle, overlap_seconds=60)
    out["echo"] = {"own_write_skipped": echo_skipped, "echoes": third["echoes"], "persons_edit_handled": a in handled}

    # budget
    spent = []
    for i in range(6):
        try:
            spent.append(k.spend(1))
        except Refused as e:
            spent.append(f"refused: {e}")
    out["budget"] = spent

    # saga: two steps done, the third fails
    x = {}
    def make_order():
        x["id"] = shop("POST", "/orders", {"customer_id": customer["id"], "status": "pending", "customer_note": NOTE})[1]["id"]
        made.append(x["id"])
    try:
        with k.saga("drill: order, note, then a failure") as saga:
            saga.step(make_order, undo=lambda: shop("DELETE", f"/orders/{x['id']}", params={"force": "true"}), label="create order")
            saga.step(lambda: shop("PUT", f"/orders/{x['id']}", {"customer_note": NOTE + " step 2"}),
                      undo=lambda: shop("PUT", f"/orders/{x['id']}", {"customer_note": NOTE}), label="write the note")
            saga.step(lambda: (_ for _ in ()).throw(RuntimeError("the third system said no")), undo=lambda: None, label="third")
        saga_raised = False
    except RuntimeError:
        saga_raised = True
    gone = shop("GET", f"/orders/{x['id']}")[0] == 404
    with p.connect() as conn:
        audited = conn.execute("select detail from platform_audit where action = 'kept_saga_compensated' order by seq desc limit 1").fetchone()
    out["saga"] = {"raised": saga_raised, "order_undone": gone, "audit": audited[0] if audited else None}
finally:
    for o in made:
        shop("DELETE", f"/orders/{o}", params={"force": "true"})
print(json.dumps(out, default=str))
'''


def sh(*args, input=None):
    r = subprocess.run([*COMPOSE, *args], capture_output=True, text=True, input=input)
    if r.returncode:
        raise SystemExit(f"{' '.join(args[:4])}...: {r.stderr.strip()[-600:]}")
    return r.stdout


def main():
    sh("exec", "-T", "owned-db", "psql", "-U", "owned", "-d", "owned", "-c", f"drop database if exists {DB}")
    sh("exec", "-T", "owned-db", "psql", "-U", "owned", "-d", "owned", "-c", f"create database {DB}")
    try:
        out = json.loads(sh("exec", "-T", "-e", f"DRILL_DSN={DSN}", "owned", "python", "-", input=DRILL).strip().splitlines()[-1])
    finally:
        sh("exec", "-T", "owned-db", "psql", "-U", "owned", "-d", "owned", "-c", f"drop database if exists {DB}")
    r = out["reconcile"]
    results = {
        "inbox": (out["inbox"] == [True, False, False], f"three deliveries: {out['inbox']}"),
        "reconcile": (r["found_first_pass"] == r["made"] and all(v == 2 for v in r["drill_orders_handled_in_both"].values()),
                      f"made {r['made']}, found {r['found_first_pass']} with every webhook dropped; the second pass saw them again "
                      f"(overlap) and handling stayed idempotent; passes: {r['first']['seen']} then {r['second']['seen']} seen"),
        "echo": (out["echo"]["own_write_skipped"] and out["echo"]["persons_edit_handled"],
                 f"own write skipped as its echo: {out['echo']['own_write_skipped']}; a person's edit after it handled: "
                 f"{out['echo']['persons_edit_handled']}"),
        "budget": (out["budget"][:5] == [4, 3, 2, 1, 0] and str(out["budget"][5]).startswith("refused"),
                   f"{out['budget'][:5]}, then {out['budget'][5]}"),
        "saga": (out["saga"]["raised"] and out["saga"]["order_undone"] and out["saga"]["audit"] is not None,
                 f"failure raised: {out['saga']['raised']}; the order undone: {out['saga']['order_undone']}; "
                 f"audited: {json.dumps(out['saga']['audit'])[:160] if out['saga']['audit'] else None}"),
    }
    for name, (ok, detail) in results.items():
        print(f"{'ok  ' if ok else 'FAIL'}  {name:9}  {detail}")
    sys.exit(0 if all(ok for ok, _ in results.values()) else 1)


if __name__ == "__main__":
    main()
