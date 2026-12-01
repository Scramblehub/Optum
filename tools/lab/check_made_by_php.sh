#!/usr/bin/env bash
# In the lab VM: made-by's PHP layer on a fixture (tests/fixtures/observe-made-by-php): a small
# front-controller app under mod_php (its own image, php:8.3-apache with mysqli) and MariaDB, on a
# Docker network of their own. curl inside the app's container makes the requests, so both ends of
# each connection are seen. Checks the edges against expected.json; removes its containers after.
#   tools/lab/check_made_by_php.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
F="$PWD/tests/fixtures/observe-made-by-php"
NET=optum-php-fixture
W=$(mktemp -d)
cleanup() {
  docker rm -f optum-php-fixture-web optum-php-fixture-db > /dev/null 2>&1 || true
  docker network rm "$NET" > /dev/null 2>&1 || true
  [ -n "${KEEP:-}" ] && echo "kept $W" || sudo rm -rf "$W"
}
trap cleanup EXIT
docker build -q -t optum-php-fixture "$F" > /dev/null
docker network create "$NET" > /dev/null
docker run -d --name optum-php-fixture-db --network "$NET" --network-alias fixture-db \
  -e MARIADB_DATABASE=fixture -e MARIADB_USER=fixture -e MARIADB_PASSWORD=fixturePassword00 \
  -e MARIADB_RANDOM_ROOT_PASSWORD=1 -v "$F/schema.sql:/docker-entrypoint-initdb.d/schema.sql:ro" mariadb:11.4 > /dev/null
docker run -d --name optum-php-fixture-web --network "$NET" -v "$F/app:/var/www/html:ro" optum-php-fixture > /dev/null
for _ in $(seq 1 60); do
  docker exec optum-php-fixture-web curl -sf localhost/customers > /dev/null 2>&1 && break
  sleep 2
done
docker exec optum-php-fixture-web curl -sf localhost/customers > /dev/null  # up, and its database
P=$(docker inspect -f '{{.State.Pid}}' optum-php-fixture-web)
PHPROOTS="/proc/$P/root" sudo -E tools/lab/made_by_probe.sh ~/node20/bin/node apache2 curl > "$W/made_by.bt"
sudo BPFTRACE_MAX_STRLEN=160 bpftrace -f json -o "$W/out.json" "$W/made_by.bt" 2> "$W/bt.err" &
BT=$!
sleep 12
r() { docker exec optum-php-fixture-web curl -sf "$@" > /dev/null; }
r localhost/customers; r -X POST localhost/invoices; r localhost/customers; r -X POST localhost/invoices
r localhost/report.php
sleep 1
sudo pkill -INT -P $BT bpftrace || true
wait $BT 2>/dev/null || true
sudo chown -R "$(id -u)" "$W"
python3 Core/observe/made_by/made_by_to_trace.py "$W/out.json" --root /var/www/html --php-build 0 \
  --php-dispatcher Router::dispatch -o "$W/edges.json"
python3 - "$W/edges.json" "$F/expected.json" <<'PY'
import json, sys
got = {(e["from"], e["to"], e["kind"], e["count"]) for e in json.load(open(sys.argv[1]))["edges"]}
want = {tuple(e) for e in json.load(open(sys.argv[2]))["edges"]}
ok = got == want
print(f"made-by php: {'ok' if ok else 'FAIL'} ({len(got & want)} of {len(want)} edges" + ("" if ok else f"; missing {sorted(want - got)}, extra {sorted(got - want)}") + ")")
sys.exit(0 if ok else 1)
PY
