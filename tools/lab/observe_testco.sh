#!/usr/bin/env bash
# In the lab VM, with the test company up there (docker compose -f testco/compose.yaml up -d --wait;
# testco/generate.py; testco/load.py; testco/company/setup_glue.sh): a business day and the company's
# own scripts run under the made-by probe, and each request credited to the function that made it, named
# as the static graph names them (optum graph testco/company). The payments webhook (Node) runs under
# tools/lab/compose.observe.yaml (interpreted JavaScript, its code logged); the recording proxy is
# probed too, so the requests it forwards join to the handlers that answer them. The automation glue
# (n8n) is credited by flow step from its own event log (made_by_n8n.py): the capture waits for the
# orders flow's next scheduled run (every 5 minutes) to take the day's orders through. Needs root (bpftrace).
#   tools/lab/observe_testco.sh [OUT_DIR]       writes OUT_DIR/{company,driver}.edges.json and .ir.json
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=${1:-/tmp/testco-observed}
mkdir -p "$OUT"
# The company's Python is the image's (python:3.12-slim: CPython 3.12.16, linked as a shared libpython),
# reached through a running container's root; the driver runs the same image.
P=$(docker inspect -f '{{.State.Pid}}' testco-company-1)
export PYTHONBIN=/proc/$P/root/usr/local/lib/libpython3.12.so.1.0
docker compose -f testco/compose.yaml -f tools/lab/compose.observe.yaml up -d --wait hooks
H=$(docker inspect -f '{{.State.Pid}}' testco-hooks-1)
# n8n's main process (not its task runner), by host pid, and its event log.
N=$(docker top testco-automation-1 -eo pid,args | awk '$2 == "node" && $3 == "/usr/local/bin/n8n" {print $1}')
NLOG=/proc/$N/root/home/node/.n8n/n8nEventLog.log
# The PHP tools (mod_php under Apache): the shop (WooCommerce) and the CRM (EspoCRM), named by their
# own PHP builds (made_by_php.bt).
SHOP=$(docker inspect -f '{{.State.Pid}}' testco-shop-1)
CRM=$(docker inspect -f '{{.State.Pid}}' testco-crm-1)
export PHPROOTS="/proc/$SHOP/root /proc/$CRM/root"
sudo rm -f "$OUT/out.json"
# MADE_BY_OBSERVER=1: the C++ observer's made-by layer (optum-observe --made-by-only) instead of bpftrace.
if [ -n "${MADE_BY_OBSERVER:-}" ]; then
  PHPARGS=()
  b=0
  for r in $PHPROOTS; do
    sudo python3 Core/observe/lang/php/php_offsets.py "$r" > "$OUT/php$b.json"
    PHPARGS+=(--php "$OUT/php$b.json")
    b=$((b + 1))
  done
  sudo build/release/Core/observe/optum-observe --made-by-only --comm python --comm node --comm mitmdump --comm apache2 \
    --python "$PYTHONBIN" --node "/proc/$H/root/usr/local/bin/node" "${PHPARGS[@]}" > "$OUT/out.json" 2> "$OUT/bt.err" &
  BT=$!
  sleep 5
else
  sudo -E tools/lab/made_by_probe.sh "/proc/$H/root/usr/local/bin/node" python node mitmdump apache2 > "$OUT/probe.bt"
  # 160 bytes of each request: a long path pushes the Host header past bpftrace's default 64.
  sudo BPFTRACE_MAX_STRLEN=160 BPFTRACE_MAX_MAP_KEYS=1000000 bpftrace -f json -o "$OUT/out.json" "$OUT/probe.bt" 2> "$OUT/bt.err" &
  BT=$!
  sleep 15
fi
# The probe's clock (monotonic) against the wall clock n8n's log uses.
python3 -c 'import time; print(time.time() - time.monotonic())' > "$OUT/clock"
E=(-e PYTHONPERFSUPPORT=1)
seen=$(sudo grep -c '"n8n.node.finished".*"Mark completed"' "$NLOG" || true)
docker compose -f testco/compose.yaml exec -T "${E[@]}" driver python /driver/business_day.py --orders 5
# n8n's orders flow runs every 5 minutes: let it take the day's paid orders through (to its last step)
# before nightly_sync.py, which does the same job (the company's duplicated glue) and would get there first.
for _ in $(seq 1 80); do
  [[ $(sudo grep -c '"n8n.node.finished".*"Mark completed"' "$NLOG" || true) -gt $seen ]] && break
  sleep 5
done
sleep 10
for s in nightly_sync.py crm_sync.py crm_catchup.py vip_report.py; do
  docker compose -f testco/compose.yaml exec -T "${E[@]}" company python "$s" > /dev/null
done
sudo pkill -INT -P $BT bpftrace || sudo pkill -INT -P $BT optum-observe || true
wait $BT 2>/dev/null || true
# The webhook's code log, named by the host's process id (the probe's), not the container's (1).
mkdir -p "$OUT/v8"
sudo cp "/proc/$H/root/tmp/v8-1.log" "$OUT/v8/v8-$H.log"
# n8n's step events only (the log also holds audit events, a user's email among them).
sudo grep -E '"eventName":"n8n\.node\.(started|finished)"' "$NLOG" > "$OUT/n8n-events.log" || true
sudo chown -R "$(id -u)" "$OUT"
# The converter: the C++ core's (optum made-by) with the C++ observer; the Python prototype's with bpftrace.
CONVERT="python3 Core/observe/made_by/made_by_to_trace.py"
[ -z "${MADE_BY_OBSERVER:-}" ] || CONVERT="build/release/Core/optum made-by"
build/release/Core/optum graph testco/company -q --adapter "python3 Core/adapters/n8n/optum_n8n.py" -o "$OUT/graph.json"
for r in company driver; do
  $CONVERT "$OUT/out.json" --root "/$r" --deployment testco/deployment.json \
    --v8-logs "$OUT/v8" --graph "$OUT/graph.json" -o "$OUT/$r.edges.json" --ir "$OUT/$r.ir.json"
done
# The PHP tools: their own code (their document roots, in their containers), each request's tables.
b=0
for t in shop crm; do  # PHPROOTS' order
  $CONVERT "$OUT/out.json" --root /var/www/html --php-build $b --deployment testco/deployment.json \
    -o "$OUT/$t.edges.json" --ir "$OUT/$t.ir.json"
  b=$((b + 1))
done
# The automation glue: its flow steps.
$CONVERT "$OUT/out.json" --root /automation --deployment testco/deployment.json \
  --graph "$OUT/graph.json" --n8n "$N=$OUT/n8n-events.log" --clock "$(cat "$OUT/clock")" \
  -o "$OUT/automation.edges.json" --ir "$OUT/automation.ir.json"
echo "written: $OUT"
