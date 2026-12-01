#!/usr/bin/env bash
# In the lab VM, with the test company up there (docker compose -f testco/compose.yaml up -d --wait;
# testco/generate.py; testco/load.py; testco/company/setup_glue.sh): a business day and the company's
# own scripts run under the made-by probe, and each request credited to the function that made it, named
# as the static graph names them (optum graph testco/company). The payments webhook (Node) runs under
# tools/lab/compose.observe.yaml (interpreted JavaScript, its code logged); the recording proxy is
# probed too, so the requests it forwards join to the handlers that answer them. Needs root (bpftrace).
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
sudo -E tools/lab/made_by_probe.sh "/proc/$H/root/usr/local/bin/node" python node mitmdump > "$OUT/probe.bt"
sudo rm -f "$OUT/out.json"
# 160 bytes of each request: a long path pushes the Host header past bpftrace's default 64.
sudo BPFTRACE_MAX_STRLEN=160 BPFTRACE_MAX_MAP_KEYS=1000000 bpftrace -f json -o "$OUT/out.json" "$OUT/probe.bt" 2> "$OUT/bt.err" &
BT=$!
sleep 15
E=(-e PYTHONPERFSUPPORT=1)
docker compose -f testco/compose.yaml exec -T "${E[@]}" driver python /driver/business_day.py --orders 5
for s in nightly_sync.py crm_sync.py crm_catchup.py vip_report.py; do
  docker compose -f testco/compose.yaml exec -T "${E[@]}" company python "$s" > /dev/null
done
sleep 2
sudo pkill -INT -P $BT bpftrace || true
wait $BT 2>/dev/null || true
# The webhook's code log, named by the host's process id (the probe's), not the container's (1).
mkdir -p "$OUT/v8"
sudo cp "/proc/$H/root/tmp/v8-1.log" "$OUT/v8/v8-$H.log"
sudo chown -R "$(id -u)" "$OUT"
build/release/Core/optum graph testco/company -q -o "$OUT/graph.json"
for r in company driver; do
  python3 Core/observe/made_by/made_by_to_trace.py "$OUT/out.json" --root "/$r" --deployment testco/deployment.json \
    --v8-logs "$OUT/v8" --graph "$OUT/graph.json" -o "$OUT/$r.edges.json" --ir "$OUT/$r.ir.json"
done
echo "written: $OUT"
