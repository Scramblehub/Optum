#!/usr/bin/env python3
"""The exit drill (docs/plans/end-goal-gaps.md, gap 1): hand the company everything it needs to run
the services Optum built, then stand them up from that alone, with no access to Optum, and check.

    python3 testco/exit_drill.py          # writes testco/data/exit/<run>/: bundle.tar.gz, MANIFEST.json, report.json

The bundle (what the customer receives):
  owned/, generated/<service>/  each service's code, migrations, plan and answers
  platform/                     the platform library (optum_platform), as the services use it
  image/Dockerfile              the image they run in
  data/<database>.sql           each service's database, dumped (the customer's own data)
  audit/<database>.jsonl        each hash-chained audit, exported, and heads.json with each head
  verify_audit.py               a standalone verifier for those chains: no Optum binary needed
  compose.yaml, .env.example    how to run it; the customer fills in its own secrets
  RUNBOOK.md                    start, stop, restore, verify, where each secret goes
  MANIFEST.json                 every file with its sha256, where it came from, and which Optum built it

The drill, in a clean stack (its own compose project and network, only the bundle mounted, no route
to Optum or the test company):
  independence  nothing in the bundle points back to Optum (repo paths, the optum binary) or holds a
                secret (the test company's credentials, the values in testco/secrets/)
  restore       each database restored; every table's rows and content digest equal the source's
  audit         every chain verifies with the bundled verifier, and its head equals the source's
  services      each service starts from the bundle and answers (the lists service serves its lists)

Read-only on the running test company: pg_dump and selects. Run from the repo root.
"""
import datetime
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
COMPOSE = ["docker", "compose", "-f", os.path.join(HERE, "compose.yaml")]
DATABASES = {"owned": "orders", "lists": "lists", "gen_orders": "generated-orders", "gen_webhook": "generated-webhook",
             "gen_lifecycle": "generated-lifecycle"}
GENERATED = ["orders", "webhook", "lifecycle"]

VERIFIER = '''#!/usr/bin/env python3
"""Verify an exported hash-chained audit (JSON lines): each entry's hash covers the one before.
    python3 verify_audit.py audit/lists.jsonl     -> "ok N entries head H", or the first broken entry"""
import hashlib, json, sys

def entry_hash(e):
    body = {k: v for k, v in e.items() if k != "hash"}
    text = e.get("prev", "") + json.dumps(body, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    return hashlib.sha256(text.encode()).hexdigest()

prev, n = "", 0
for n, line in enumerate(open(sys.argv[1], encoding="utf-8"), 1):
    e = json.loads(line)
    if e.get("prev", "") != prev or entry_hash(e) != e["hash"]:
        sys.exit(f"broken at entry {n} (seq {e.get('seq')})")
    prev = e["hash"]
print(f"ok {n} entries head {prev}")
'''

RUNBOOK = """# Running your services without Optum

Everything here is yours: the code, your data, and the audit trails. Nothing needs Optum to run.

## Start

1. Copy `.env.example` to `.env`, and fill in your own secrets:
   - the database password;
   - each kept tool's credentials (the shop, accounting, the CRM). The services won't start without
     them: no secret is ever in the code.
2. `docker compose up -d db`, then restore your data: `./restore.sh` (it loads `data/*.sql`).
3. `docker compose up -d`.

## Check

- **Your audit trails:** `python3 verify_audit.py audit/<database>.jsonl` for each one. Each head must
  equal the one in `audit/heads.json`.
- **Each service's health:** `docker compose ps` shows them up; the lists service answers
  `GET /health`.

## Day to day

- **Modes:** each service reads `MODE` (`shadow` writes nothing; `live` acts). Switch with care: it's
  your production.
- **Backups:** `pg_dump` per database, as in `data/`. The platform keeps every write in a transaction,
  with its audit entry.
- **Code:** each service's code is in `owned/` and `generated/`, with its migrations. Migrations run on
  start, and each has a way back (`.down.sql`).
- **Secrets:** live only in `.env`, never in the code.
"""


def sh(*args, input=None, check=True):
    r = subprocess.run(args, capture_output=True, text=True, input=input)
    if check and r.returncode:
        raise SystemExit(f"{' '.join(args[:6])}...: {r.stderr.strip()[-500:]}")
    return r.stdout


def psql_src(db, sql):
    return sh(*COMPOSE, "exec", "-T", "owned-db", "psql", "-U", "owned", "-d", db, "-At", "-c", sql).strip()


def digest_sql():
    return ("select string_agg(t || ':' || n, ',' order by t) from (select table_name as t, "
            "(xpath('/row/c/text()', query_to_xml(format('select count(*) || '' '' || md5(coalesce(string_agg(x::text, ''|'' order by x::text), '''')) "
            "as c from %I x', table_name), false, true, '')))[1]::text as n from information_schema.tables "
            "where table_schema = 'public' and table_type = 'BASE TABLE') s")


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 16), b""):
            h.update(block)
    return h.hexdigest()


def build_bundle(bundle, run):
    os.makedirs(bundle)
    src = {}
    # Code.
    shutil.copytree(os.path.join(HERE, "owned"), os.path.join(bundle, "owned"), ignore=shutil.ignore_patterns("__pycache__"))
    for g in GENERATED:
        shutil.copytree(os.path.join(HERE, "generated", g), os.path.join(bundle, "generated", g), ignore=shutil.ignore_patterns("__pycache__"))
    shutil.copytree(os.path.join(ROOT, "Core", "platform", "python"), os.path.join(bundle, "platform"), ignore=shutil.ignore_patterns("__pycache__"))
    os.makedirs(os.path.join(bundle, "image"))
    shutil.copy(os.path.join(HERE, "company", "Dockerfile"), os.path.join(bundle, "image", "Dockerfile"))
    # Data and audits, each dump taken when its tables' digest held still around it.
    os.makedirs(os.path.join(bundle, "data"))
    os.makedirs(os.path.join(bundle, "audit"))
    heads, digests = {}, {}
    for db in DATABASES:
        for attempt in range(5):
            before = psql_src(db, digest_sql())
            dump = sh(*COMPOSE, "exec", "-T", "owned-db", "pg_dump", "-U", "owned", "-d", db, "--no-owner", "--no-privileges")
            after = psql_src(db, digest_sql())
            if before == after:
                break
            time.sleep(3)
        else:
            raise SystemExit(f"{db}: kept changing while it was dumped")
        open(os.path.join(bundle, "data", f"{db}.sql"), "w").write(dump)
        digests[db] = before
        rows = psql_src(db, "select coalesce(json_agg(json_build_object('seq', seq, 'at', at, 'actor', actor, 'action', action, "
                            "'subject', subject, 'detail', detail, 'prev', prev, 'hash', hash) order by seq), '[]') from platform_audit")
        entries = json.loads(rows)
        with open(os.path.join(bundle, "audit", f"{db}.jsonl"), "w", encoding="utf-8") as f:
            f.writelines(json.dumps(e, ensure_ascii=False) + "\n" for e in entries)
        heads[db] = entries[-1]["hash"] if entries else ""
    json.dump(heads, open(os.path.join(bundle, "audit", "heads.json"), "w"), indent=1)
    open(os.path.join(bundle, "verify_audit.py"), "w").write(VERIFIER)
    open(os.path.join(bundle, "RUNBOOK.md"), "w").write(RUNBOOK)
    # How to run it: the customer's own secrets go in .env.
    env = ["POSTGRES_PASSWORD=change-me", "MODE=shadow", "SHOP_URL=https://your-shop.example/wp-json/wc/v3", "SHOP_USER=", "SHOP_PASSWORD=",
           "ACCOUNTING_URL=https://your-accounting.example/jsonrpc", "ACCOUNTING_DB=", "ACCOUNTING_UID=", "ACCOUNTING_PASSWORD=",
           "CRM_URL=https://your-crm.example/api/v1", "CRM_USER=", "CRM_PASSWORD="]
    open(os.path.join(bundle, ".env.example"), "w").write("\n".join(env) + "\n")
    dsn = "postgresql://owned:${POSTGRES_PASSWORD}@db:5432/"
    svc = lambda name, cmd, mounts, db, dsn_var="SERVICE_DSN", port=None: (  # noqa: E731
        f"  {name}:\n    build: ./image\n    command: [\"python\", \"{cmd}\"]\n    depends_on:\n      db: {{condition: service_healthy}}\n"
        f"    env_file: .env\n    environment:\n      {dsn_var}: {dsn}{db}\n      PYTHONPATH: /platform\n"
        + (f"      PORT: \"{port}\"\n" if port else "") + f"    volumes: [{', '.join(mounts)}]\n")
    base = ['"./owned:/owned:ro"', '"./platform:/platform:ro"', '"./state:/data"']
    compose = ("# Your services, run from this folder alone. Fill .env first (see RUNBOOK.md).\nservices:\n"
               "  db:\n    image: postgres:16-alpine\n    environment:\n      POSTGRES_USER: owned\n      POSTGRES_PASSWORD: ${POSTGRES_PASSWORD}\n"
               "      POSTGRES_DB: owned\n    healthcheck:\n      test: [\"CMD-SHELL\", \"pg_isready -U owned -d owned\"]\n      interval: 2s\n      retries: 30\n"
               + svc("orders", "/owned/orders_service.py", base, "owned", "OWNED_DSN")
               + svc("lists", "/owned/lists_service.py", base, "lists", port=7200)
               + "".join(svc(f"generated-{g}", "/generated/service.py", [f'"./generated/{g}:/generated:ro"', '"./platform:/platform:ro"'],
                             f"gen_{g}", port=7100 + i + 1) for i, g in enumerate(GENERATED)))
    open(os.path.join(bundle, "compose.yaml"), "w").write(compose)
    open(os.path.join(bundle, "restore.sh"), "w").write(
        "#!/bin/sh\n# Load your data: one database per file in data/.\nset -e\nfor f in data/*.sql; do\n  db=$(basename \"$f\" .sql)\n"
        "  docker compose exec -T db psql -U owned -d owned -c \"create database $db\" 2>/dev/null || true\n"
        "  docker compose exec -T db psql -q -U owned -d \"$db\" < \"$f\"\ndone\n")
    os.chmod(os.path.join(bundle, "restore.sh"), 0o755)
    os.makedirs(os.path.join(bundle, "state", "stage1"))
    os.makedirs(os.path.join(bundle, "state", "stage2"))
    # The manifest.
    optum = sh("git", "-C", ROOT, "rev-parse", "--short", "HEAD").strip()
    files = []
    for dp, _, fs in os.walk(bundle):
        for f in sorted(fs):
            p = os.path.join(dp, f)
            files.append({"path": os.path.relpath(p, bundle), "sha256": sha(p), "bytes": os.path.getsize(p)})
    json.dump({"manifest_version": "0.1", "run": run, "built_by": f"Optum at {optum}", "files": sorted(files, key=lambda x: x["path"]),
               "databases": list(DATABASES), "rule": "every file the customer needs to run its services without Optum"},
              open(os.path.join(bundle, "MANIFEST.json"), "w"), indent=1)
    return heads, digests


def independence(bundle):
    """Nothing points back to Optum, nothing holds a secret."""
    secrets = set()
    sec_file = os.path.join(HERE, "secrets", "secrets.env")
    if os.path.exists(sec_file):
        for line in open(sec_file):
            m = re.match(r'\s*[A-Za-z0-9_]+\s*=\s*"?([^"\s]+)', line)
            if m and len(m.group(1)) >= 8:
                secrets.add(m.group(1))
    compose_src = open(os.path.join(HERE, "compose.yaml")).read()
    secrets |= set(re.findall(r"(?:PASSWORD|_TOKEN|_KEY)\s*:\s*([A-Za-z0-9]{10,})", compose_src))
    back = re.compile(r"/home/|Desktop/Optum|build/release|Core/(src|include|cli)|\.claude/")
    found_back, found_secret = [], []
    for dp, _, fs in os.walk(bundle):
        for f in fs:
            p = os.path.join(dp, f)
            text = open(p, errors="replace").read()
            if back.search(text):
                found_back.append(os.path.relpath(p, bundle))
            if any(s in text for s in secrets):
                found_secret.append(os.path.relpath(p, bundle))
    mounts = re.findall(r'"(\.?/[^":]+):', open(os.path.join(bundle, "compose.yaml")).read())
    outside = [m for m in mounts if not m.startswith("./")]
    return {"points_back_to_optum": found_back, "holds_a_secret": found_secret, "mounts_outside_the_bundle": outside,
            "secrets_checked": len(secrets)}


def clean_room(bundle_tar, heads, digests):
    """Unpack the bundle somewhere new and run it as its own project, its own network, nothing else."""
    out = {}
    with tempfile.TemporaryDirectory() as tmp:
        with tarfile.open(bundle_tar) as t:
            t.extractall(tmp, filter="data")
        b = os.path.join(tmp, "bundle")
        env = ["POSTGRES_PASSWORD=" + hashlib.sha256(os.urandom(16)).hexdigest()[:20], "MODE=shadow", "SHOP_URL=http://no-such-shop.invalid",
               "SHOP_USER=x", "SHOP_PASSWORD=x", "ACCOUNTING_URL=http://no-such-accounting.invalid", "ACCOUNTING_DB=x", "ACCOUNTING_UID=1",
               "ACCOUNTING_PASSWORD=x", "CRM_URL=http://no-such-crm.invalid", "CRM_USER=x", "CRM_PASSWORD=x"]
        open(os.path.join(b, ".env"), "w").write("\n".join(env) + "\n")
        dc = ["docker", "compose", "-p", "optum-exit-drill", "--project-directory", b, "-f", os.path.join(b, "compose.yaml")]
        try:
            sh(*dc, "up", "-d", "--build", "db")
            for _ in range(60):
                if subprocess.run([*dc, "exec", "-T", "db", "pg_isready", "-U", "owned", "-d", "owned"], capture_output=True).returncode == 0:
                    break
                time.sleep(1)
            time.sleep(2)
            r = subprocess.run(["sh", "restore.sh"], cwd=b, capture_output=True, text=True,
                               env={**os.environ, "COMPOSE_PROJECT_NAME": "optum-exit-drill"})
            out["restore_script"] = r.returncode == 0 or r.stderr.strip()[-300:]
            restored = {}
            for db in DATABASES:
                restored[db] = sh(*dc, "exec", "-T", "db", "psql", "-U", "owned", "-d", db, "-At", "-c", digest_sql()).strip()
            out["restore"] = {db: restored[db] == digests[db] for db in DATABASES}
            audits = {}
            for db in DATABASES:
                v = subprocess.run([sys.executable, os.path.join(b, "verify_audit.py"), os.path.join(b, "audit", f"{db}.jsonl")],
                                   capture_output=True, text=True)
                head = v.stdout.strip().split("head ")[-1] if v.returncode == 0 else None
                audits[db] = {"verifies": v.returncode == 0, "head_matches": head == heads[db], "detail": (v.stdout or v.stderr).strip()[:80]}
            out["audit"] = audits
            sh(*dc, "up", "-d", "--build")
            time.sleep(12)
            ps = json.loads("[" + ",".join(sh(*dc, "ps", "--format", "json", "-a").strip().splitlines()) + "]")
            out["services_running"] = {p["Service"]: p["State"] for p in ps}
            probe = ("import urllib.request, json; print(len(json.loads(urllib.request.urlopen('http://localhost:7200/lists/vips', timeout=10).read())), "
                     "json.loads(urllib.request.urlopen('http://localhost:7200/health', timeout=10).read())['ok'])")
            r = subprocess.run([*dc, "exec", "-T", "lists", "python", "-c", probe], capture_output=True, text=True)
            vips_restored = sh(*dc, "exec", "-T", "db", "psql", "-U", "owned", "-d", "lists", "-At", "-c", "select count(*) from vips").strip()
            got = r.stdout.split()
            out["lists_serves"] = {"answered": r.returncode == 0, "vips_served": int(got[0]) if got else None,
                                   "vips_in_restored_data": int(vips_restored), "health_ok": got[1] == "True" if len(got) > 1 else None}
            logs = sh(*dc, "logs", "--no-color", check=False)
            out["errors_in_logs"] = sorted({ln.split("|", 1)[0].strip() for ln in logs.splitlines() if "Traceback" in ln})
        finally:
            subprocess.run([*dc, "down", "-v", "--rmi", "local"], capture_output=True)
    return out


def main():
    run = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out_dir = os.path.join(HERE, "data", "exit", run)
    os.makedirs(out_dir)
    with tempfile.TemporaryDirectory() as tmp:
        bundle = os.path.join(tmp, "bundle")
        print("1. the bundle")
        heads, digests = build_bundle(bundle, run)
        shutil.copy(os.path.join(bundle, "MANIFEST.json"), os.path.join(out_dir, "MANIFEST.json"))
        ind = independence(bundle)
        tar = os.path.join(out_dir, "bundle.tar.gz")
        with tarfile.open(tar, "w:gz") as t:
            t.add(bundle, arcname="bundle")
    print(f"   {len(json.load(open(os.path.join(out_dir, 'MANIFEST.json')))['files'])} files, {os.path.getsize(tar) // 1024} KB")
    print("2. the clean room")
    room = clean_room(tar, heads, digests)
    report = {"run": run, "independence": ind, **room}
    json.dump(report, open(os.path.join(out_dir, "report.json"), "w"), indent=1)
    checks = {
        "independence": not ind["points_back_to_optum"] and not ind["holds_a_secret"] and not ind["mounts_outside_the_bundle"],
        "restore": all(room.get("restore", {}).values()),
        "audit": all(a["verifies"] and a["head_matches"] for a in room.get("audit", {}).values()),
        "services": all(s == "running" for n, s in room.get("services_running", {}).items()) and room.get("lists_serves", {}).get("answered"),
        "lists serves its data": room.get("lists_serves", {}).get("vips_served") == room.get("lists_serves", {}).get("vips_in_restored_data"),
    }
    for name, ok in checks.items():
        print(f"{'ok  ' if ok else 'FAIL'}  {name}")
    print(f"details: {os.path.join(out_dir, 'report.json')}")
    sys.exit(0 if all(checks.values()) else 1)


if __name__ == "__main__":
    main()
