#!/usr/bin/env bash
# In the lab VM: the made-by probe's three harder cases, each a fixture in tests/fixtures/ with
# its expected edges (see docs/notes/2026-11-28-made-by-tls-keepalive-asyncio.md):
#   keepalive   Node requests on one pooled socket (observe-made-by-keepalive)
#   tls         HTTPS and Postgres over TLS, from Python and Node, read at SSL_write (observe-made-by-tls)
#   asyncio     Python asyncio clients whose writes happen in the event loop (observe-made-by-asyncio)
#   fetch       Node fetch (undici), written from undici's async code (observe-made-by-fetch)
#   preload     overlapping fetch calls to two servers, with the Node preload (observe-made-by-preload)
# usage: tools/lab/check_made_by_more.sh keepalive|tls|asyncio|fetch|preload
# The processes run under their own names (agentnode, agentpy3: hard links of node and python3.12,
# NODE_NAME / PY_NAME) so that probes on other sessions' node and python3 processes stay apart.
set -euo pipefail
cd "$(dirname "$0")/../.."
CASE=${1:?keepalive|tls|asyncio|fetch|preload}
F="$PWD/tests/fixtures/observe-made-by-$CASE"
NODE=~/node20/bin/${NODE_NAME:-agentnode}
PY=${PY_NAME:-agentpy3}
W=$(mktemp -d)
[ "$CASE" != tls ] || export MADE_BY_TLS=1
[ "$CASE" != asyncio ] || export MADE_BY_ASYNCIO=1
# MADE_BY_OBSERVER=1: the C++ observer's made-by layer (optum-observe --made-by-only) instead of bpftrace.
if [ -n "${MADE_BY_OBSERVER:-}" ]; then
  sudo build/release/Core/observe/optum-observe --made-by-only --comm "$PY" --comm "${NODE_NAME:-agentnode}" \
    --node ~/node20/bin/node > "$W/out.json" 2> "$W/bt.err" &
  BT=$!
  sleep 3
else
  tools/lab/made_by_probe.sh ~/node20/bin/node "$PY" "${NODE_NAME:-agentnode}" > "$W/made_by.bt"
  sudo BPFTRACE_STRLEN=128 bpftrace -f json -o "$W/out.json" "$W/made_by.bt" 2> "$W/bt.err" &
  BT=$!
  sleep 12
fi
# The converter: the C++ core's (optum made-by) with the C++ observer; the Python prototype's with bpftrace.
CONVERT="python3 Core/observe/made_by/made_by_to_trace.py"
[ -z "${MADE_BY_OBSERVER:-}" ] || CONVERT="${OPTUM:-build/release/Core/optum} made-by"
cd "$W"
PIDS=""
case $CASE in
  tls)
    mkdir "$W/cert"
    openssl req -x509 -newkey rsa:2048 -nodes -keyout "$W/cert/key.pem" -out "$W/cert/cert.pem" -days 2 \
      -subj /CN=127.0.0.1 -addext subjectAltName=IP:127.0.0.1 2> /dev/null
    "$PY" "$F/tls_server.py" "$W/cert" & PIDS="$!"
    sleep 1
    PYTHONPERFSUPPORT=1 "$PY" "$F/client.py" "$W/cert"
    "$NODE" --log-code "--logfile=$W/v8-%p.log" --no-logfile-per-isolate "$F/node_client.js" "$W/cert" ;;
  asyncio)
    "$PY" "$F/server.py" & PIDS="$!"
    sleep 1
    PYTHONPERFSUPPORT=1 "$PY" "$F/client.py" ;;
  keepalive|fetch|preload)
    "$NODE" "$F/server.js" & PIDS="$!"
    sleep 1
    PRE=()
    [ "$CASE" != preload ] || PRE=(--require "${F%/tests/*}/Core/observe/lang/js/optum_node_preload.js")
    "$NODE" "${PRE[@]}" --log-code "--logfile=$W/v8-%p.log" --no-logfile-per-isolate "$F/client.js" ;;
esac
sleep 1
[ -z "$PIDS" ] || kill $PIDS
sudo pkill -INT -P $BT bpftrace || sudo pkill -INT -P $BT optum-observe || true
wait $BT 2>/dev/null || true
cd - > /dev/null
OPTUM=${OPTUM:-$HOME/optum/build/release/Core/optum}
"$OPTUM" graph "$F" -q -o "$W/graph.json"
$CONVERT "$W/out.json" --root "$F" --v8-logs "$W" --graph "$W/graph.json" -o "$W/edges.json"
cp "$W/edges.json" "${EDGES_OUT:-/dev/null}" 2>/dev/null || true
python3 - "$W/edges.json" "$F/expected.json" "$CASE" <<'PY'
import json, sys
got = {(e["from"], e["to"], e["kind"], e["count"]) for e in json.load(open(sys.argv[1]))["edges"]}
want = {tuple(e) for e in json.load(open(sys.argv[2]))["edges"]}
ok = got == want
print(f"made-by {sys.argv[3]}: {'ok' if ok else 'FAIL'} ({len(got & want)} of {len(want)} edges" + ("" if ok else f"; missing {sorted(want - got)}, extra {sorted(got - want)}") + ")")
sys.exit(0 if ok else 1)
PY
[ -n "${KEEP:-}" ] && echo "kept $W" || rm -rf "$W"
