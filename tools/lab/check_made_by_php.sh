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
  # A JSON list: PHP answered from its database (a PHP error page is also HTTP 200, while MariaDB starts).
  docker exec optum-php-fixture-web curl -sf localhost/customers 2> /dev/null | grep -q '^\[' && break
  sleep 2
done
docker exec optum-php-fixture-web curl -sf localhost/customers | grep -q '^\['  # up, and its database
P=$(docker inspect -f '{{.State.Pid}}' optum-php-fixture-web)
# The made-by layer of the C++ observer (optum-observe --made-by-only).
sudo python3 Core/observe/lang/php/php_offsets.py "/proc/$P/root" > "$W/php0.json"
sudo build/release/Core/observe/optum-observe --made-by-only --comm apache2 --comm curl --php "$W/php0.json" \
  > "$W/out.json" 2> "$W/observe.err" &
OB=$!
sleep 3
CONVERT="${OPTUM:-build/release/Core/optum} made-by"  # the converter, in the C++ core
r() { docker exec optum-php-fixture-web curl -sf "$@" > /dev/null; }
r localhost/customers; r -X POST localhost/invoices; r localhost/customers; r -X POST localhost/invoices
r localhost/report.php
sleep 1
sudo pkill -INT -P $OB optum-observe || true
wait $OB 2>/dev/null || true
sudo chown -R "$(id -u)" "$W"
$CONVERT "$W/out.json" --root /var/www/html --php-build 0 \
  --php-dispatcher Router::dispatch -o "$W/edges.json"
python3 - "$W/edges.json" "$F/expected.json" <<'PY'
import json, sys
got = {(e["from"], e["to"], e["kind"], e["count"]) for e in json.load(open(sys.argv[1]))["edges"]}
want = {tuple(e) for e in json.load(open(sys.argv[2]))["edges"]}
ok = got == want
print(f"made-by php: {'ok' if ok else 'FAIL'} ({len(got & want)} of {len(want)} edges" + ("" if ok else f"; missing {sorted(want - got)}, extra {sorted(got - want)}") + ")")
sys.exit(0 if ok else 1)
PY
