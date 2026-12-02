#!/usr/bin/env bash
# In the lab VM: who made each request of a Go program (tests/fixtures/observe-made-by-go), with the
# C++ observer (optum-observe --made-by-only --native) and converter (optum made-by). net/http's
# client posts over plain HTTP and HTTPS to a Python server; every request must be credited to the Go
# function that asked for it and joined to the handler (expected.json). Needs root, Go and Python 3.12.
set -euo pipefail
cd "$(dirname "$0")/../.."
F="$PWD/tests/fixtures/observe-made-by-go"
PY=${PY_NAME:-agentpy3}
W=$(mktemp -d)
(cd "$F" && go build -o "$W/gofixture" .)
mkdir "$W/cert"
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$W/cert/key.pem" -out "$W/cert/cert.pem" -days 2 \
  -subj /CN=127.0.0.1 -addext subjectAltName=IP:127.0.0.1 2> /dev/null
sudo build/release/Core/observe/optum-observe --made-by-only --comm gofixture --comm "$PY" --native "$W/gofixture" \
  > "$W/out.json" 2> "$W/observe.err" &
OB=$!
sleep 3
PYTHONPERFSUPPORT=1 "$PY" "$F/server.py" "$W/cert" & S=$!
sleep 1
"$W/gofixture"
sleep 1
kill $S
sudo pkill -INT -P $OB optum-observe || true
wait $OB 2>/dev/null || true
build/release/Core/optum made-by "$W/out.json" --root "$F" -o "$W/edges.json" 2> /dev/null
python3 - "$W/edges.json" "$F/expected.json" <<'PY'
import json, sys
got = {(e["from"], e["to"], e["kind"], e["count"]) for e in json.load(open(sys.argv[1]))["edges"]}
want = {tuple(e) for e in json.load(open(sys.argv[2]))["edges"]}
ok = got == want
print(f"made-by go: {'ok' if ok else 'FAIL'} ({len(got & want)} of {len(want)} edges" + ("" if ok else f"; missing {sorted(want - got)}, extra {sorted(got - want)}") + ")")
sys.exit(0 if ok else 1)
PY
[ -n "${KEEP:-}" ] && echo "kept $W" || rm -rf "$W"
