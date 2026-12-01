#!/usr/bin/env bash
# In the lab VM: one JavaScript plateau repository's tests run under the kernel observer
# (Core/observe/lang/js/js_calls.bt, node --jitless) and turned into an Optum trace, mapped to the
# graph of the same source as the profiler tracer maps its profiles. Needs root (bpftrace) and the
# official node build (~/node20: its InterpreterEntryTrampoline symbol and V8 metadata).
#
#   tools/lab/plateau_js.sh NAME ROOT_REL      NAME: the checkout in ~/repos/NAME
# Writes ~/results/js-NAME.obs.json, js-NAME.graph.json and logs.
set -euo pipefail
NAME=$1 ROOT_REL=$2
OPTUM="$(cd "$(dirname "$0")/../.." && pwd)"
REPO="$HOME/repos/$NAME" ROOT="$HOME/repos/$NAME/$ROOT_REL" OUT="$HOME/results" NODE="$HOME/node20/bin/node"
LOGS="$OUT/js-$NAME.v8logs"
mkdir -p "$OUT"
rm -rf "$LOGS" && mkdir -p "$LOGS"
export PATH="$HOME/node20/bin:$PATH"
F=(--jitless --log-code "--logfile=$LOGS/v8-%p.log" --no-logfile-per-isolate)
cd "$REPO"
case "$NAME" in
  commander.js) tests() { node "${F[@]}" --test; } ;;
  chalk)        tests() { node "${F[@]}" --test test/[!_]*.js; } ;;
  marked)       tests() { node "${F[@]}" --test test/run-spec-tests.js; node "${F[@]}" --test test/unit/*.test.js; node "${F[@]}" test/cjs-test.cjs; node "${F[@]}" test/umd-test.js; } ;;
  node-semver)  tests() { find test -name "*.js" -not -path "*/fixtures/*" | sort | while read -r f; do node "${F[@]}" "$f" > /dev/null 2>&1 || true; done; } ;;
  # mocha's lib/cli/cli.js, not bin/mocha.js: the launcher restarts itself in a child node for node
  # options (--enable-source-maps), and that child wouldn't carry V8's flags.
  yargs)        tests() { node "${F[@]}" --enable-source-maps node_modules/mocha/lib/cli/cli.js ./test/*.mjs --require ./test/before.mjs --timeout=24000; } ;;
  *) echo "no recipe for $NAME" >&2; exit 2 ;;
esac
"$OPTUM/tools/lab/js_probe.sh" "$NODE" > "$OUT/js-$NAME.bt"
sudo rm -f "$OUT/js-$NAME.calls.json"
sudo BPFTRACE_MAX_MAP_KEYS=4000000 bpftrace -q -f json -o "$OUT/js-$NAME.calls.json" "$OUT/js-$NAME.bt" 2> "$OUT/js-$NAME.bt.log" &
BT=$!
sleep 5
t0=$(date +%s)
tests > "$OUT/js-$NAME.test.log" 2>&1 || echo "[$NAME] some tests failed (js-$NAME.test.log)" >&2
t1=$(date +%s)
sudo pkill -INT -P "$BT" bpftrace 2>/dev/null || true
wait "$BT" 2>/dev/null || true
"$OPTUM/build/release/Core/optum" graph "$ROOT" -q -o "$OUT/js-$NAME.graph.json"
python3 "$OPTUM/Core/observe/lang/js/js_calls_to_trace.py" "$OUT/js-$NAME.calls.json" --logs "$LOGS" --graph "$OUT/js-$NAME.graph.json" --root "$ROOT" \
  -o "$OUT/js-$NAME.obs.json" 2> "$OUT/js-$NAME.conv.log"
echo "[$NAME] done in $((t1 - t0))s: $(python3 -c "import json; d=json.load(open('$OUT/js-$NAME.obs.json')); print(len(d['calls']), 'edges;', d['stats'])")"
