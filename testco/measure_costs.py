#!/usr/bin/env python3
"""Measures what the owned replacements use while the test company does business (docs/plans/
phase3.md, "What it costs": the running side, measured). Facts only: the prices that turn them into
money are in testco/costs/inputs.json, labelled with their basis.

    python3 testco/measure_costs.py --orders 8 --seed 70 [-o testco/costs/measurements.json]
    python3 testco/measure_costs.py --stage 2 --signups 30 --seed 71 -o testco/costs/stage2-measurements.json

During a business day of N orders it samples each service's CPU and memory (docker stats, every
second), then reads each service database's size and row counts and the size of a compressed
backup. Run from the repo root with the test company up and the generated services live.
"""
import argparse
import datetime
import json
import os
import subprocess
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
COMPOSE = ["docker", "compose", "-f", os.path.join(HERE, "compose.yaml")]
STAGES = {  # what each stage's owned side runs: its services and their databases
    1: (["generated-orders", "generated-webhook", "owned", "owned-db"],
        {"gen_orders": "generated-orders", "gen_webhook": "generated-webhook", "owned": "owned"}),
    2: (["owned-lists", "owned-db"], {"lists": "owned-lists"}),
}


def container(service):
    return subprocess.run([*COMPOSE, "ps", "-q", service], capture_output=True, text=True).stdout.strip()


def sample(ids, out, stop):
    while not stop.is_set():
        line = subprocess.run(["docker", "stats", "--no-stream", "--format", "{{.ID}}|{{.CPUPerc}}|{{.MemUsage}}", *ids.values()],
                              capture_output=True, text=True).stdout
        for row in line.splitlines():
            cid, cpu, mem = row.split("|")
            name = next(n for n, i in ids.items() if i.startswith(cid) or cid.startswith(i[:12]))
            used = mem.split("/")[0].strip()
            mb = float(used[:-3]) * (1024 if used.endswith("GiB") else 1 / 1024 if used.endswith("KiB") else 1)
            out.setdefault(name, []).append((float(cpu.rstrip("%")) / 100.0, mb))
        time.sleep(1)


def psql(db, sql):
    return subprocess.run([*COMPOSE, "exec", "-T", "owned-db", "psql", "-U", "owned", "-d", db, "-At", "-c", sql],
                          capture_output=True, text=True).stdout.strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--stage", type=int, default=1, choices=sorted(STAGES))
    ap.add_argument("--orders", type=int, default=8)
    ap.add_argument("--signups", type=int, default=0, help="stage 2: sign-ups through the website form (its cases)")
    ap.add_argument("--notes", type=int, default=3)
    ap.add_argument("--seed", type=int, default=70)
    ap.add_argument("-o", "--out", default=os.path.join(HERE, "costs", "measurements.json"))
    a = ap.parse_args()
    SERVICES, DATABASES = STAGES[a.stage]
    ids = {s: container(s) for s in SERVICES if container(s)}
    samples, stop = {}, threading.Event()
    t = threading.Thread(target=sample, args=(ids, samples, stop))
    start = time.time()
    t.start()
    day = ["--orders", str(a.orders), "--seed", str(a.seed)]
    if a.stage == 2:
        day += ["--signups", str(a.signups), "--notes", str(a.notes)]
    subprocess.run([*COMPOSE, "exec", "-T", "driver", "python", "/driver/business_day.py", *day], check=True, capture_output=True)
    if a.stage == 2:  # its scheduled job, inside the measured window
        subprocess.run([*COMPOSE, "exec", "-T", "driver", "python", "-c",
                        "import requests; requests.post('http://owned-lists.testco.internal:7200/jobs/vips', timeout=600)"],
                       check=True, capture_output=True)
    time.sleep(3)
    stop.set()
    t.join()
    window = time.time() - start
    containers = {}
    for name, rows in samples.items():
        cpu = [c for c, _ in rows]
        mem = [m for _, m in rows]
        containers[name] = {"cpu_avg_vcpu": round(sum(cpu) / len(cpu), 4), "cpu_peak_vcpu": round(max(cpu), 4),
                            "cpu_seconds": round(sum(cpu) * window / len(cpu), 2),
                            "mem_avg_mb": round(sum(mem) / len(mem), 1), "mem_peak_mb": round(max(mem), 1), "samples": len(rows)}
    databases = {}
    for db, service in DATABASES.items():
        size = psql(db, "select pg_database_size(current_database())")
        handled = psql(db, "select count(*) from platform_idempotency where state = 'done'")
        dump = subprocess.run([*COMPOSE, "exec", "-T", "owned-db", "pg_dump", "-U", "owned", "-d", db, "-Fc"], capture_output=True)
        databases[db] = {"service": service, "bytes": int(size or 0), "cases_handled": int(handled or 0),
                         "backup_bytes": len(dump.stdout)}
    m = {"measured_at": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
         "basis": "measured on the test company (docker stats every second; database sizes; a compressed backup)",
         "window_seconds": round(window, 1), "orders": a.orders, "containers": containers, "databases": databases}
    if a.stage == 2:
        m.update({"stage": 2, "cases": a.signups, "case": "sign-up"})
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    json.dump(m, open(a.out, "w"), indent=1)
    print(json.dumps({k: m[k] for k in ("window_seconds", "orders")}), "->", a.out)
    for n, c in containers.items():
        print(f"  {n:18} cpu avg {c['cpu_avg_vcpu']:.3f} vCPU, {c['cpu_seconds']:.1f} cpu-s; mem avg {c['mem_avg_mb']:.0f} MB")
    for db, d in databases.items():
        print(f"  {db:18} {d['bytes'] / 1e6:.1f} MB, {d['cases_handled']} handled, backup {d['backup_bytes'] / 1e3:.0f} kB")


if __name__ == "__main__":
    main()
