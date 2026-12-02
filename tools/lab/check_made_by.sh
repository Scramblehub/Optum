#!/usr/bin/env bash
# In the lab VM (tools/lab/lab.sh run tools/lab/check_made_by.sh): who made each request, in each
# language. tests/fixtures/observe-made-by: a Python client posts to a Node service and writes to
# Postgres; the Node service posts to a Python ledger. Every HTTP request and SQL statement must be
# credited to the function that made it, and every HTTP request to the function that handled it on the
# server (expected.json). Needs root (bpftrace), the official node
# build in ~/node20, Python 3.12 with psycopg2, and Postgres with the shopx database (user lab).
set -euo pipefail
cd "$(dirname "$0")/../.."
F="$PWD/tests/fixtures/observe-made-by"
W=$(mktemp -d)
# MADE_BY_OBSERVER=1: the C++ observer's made-by layer (optum-observe --made-by-only) instead of bpftrace.
if [ -n "${MADE_BY_OBSERVER:-}" ]; then
  sudo build/release/Core/observe/optum-observe --made-by-only --comm python3 --comm node --node ~/node20/bin/node > "$W/out.json" 2> "$W/bt.err" &
  BT=$!
  sleep 3
else
  tools/lab/made_by_probe.sh ~/node20/bin/node python3 node > "$W/made_by.bt"
  sudo bpftrace -f json -o "$W/out.json" "$W/made_by.bt" 2> "$W/bt.err" &
  BT=$!
  sleep 12
fi
# The converter: the C++ core's (optum made-by) with the C++ observer; the Python prototype's with bpftrace.
CONVERT="python3 Core/observe/made_by/made_by_to_trace.py"
[ -z "${MADE_BY_OBSERVER:-}" ] || CONVERT="${OPTUM:-build/release/Core/optum} made-by"
cd "$W"
PYTHONPERFSUPPORT=1 python3 "$F/ledger.py" & L=$!
~/node20/bin/node --log-code "--logfile=$W/v8-%p.log" --no-logfile-per-isolate "$F/service.js" & S=$!
sleep 1.5
PYTHONPERFSUPPORT=1 python3 "$F/client.py"
sleep 1
kill $S $L
sudo pkill -INT -P $BT bpftrace || sudo pkill -INT -P $BT optum-observe || true
wait $BT 2>/dev/null || true
cd - > /dev/null
build/release/Core/optum graph "$F" -q -o "$W/graph.json"
$CONVERT "$W/out.json" --root "$F" --v8-logs "$W" --graph "$W/graph.json" -o "$W/edges.json" 2>/dev/null
python3 - "$W/edges.json" "$F/expected.json" <<'PY'
import json, sys
got = {(e["from"], e["to"], e["kind"], e["count"]) for e in json.load(open(sys.argv[1]))["edges"]}
want = {tuple(e) for e in json.load(open(sys.argv[2]))["edges"]}
ok = got == want
print(f"made-by: {'ok' if ok else 'FAIL'} ({len(got & want)} of {len(want)} edges" + ("" if ok else f"; missing {sorted(want - got)}, extra {sorted(got - want)}") + ")")
sys.exit(0 if ok else 1)
PY
rm -rf "$W"
