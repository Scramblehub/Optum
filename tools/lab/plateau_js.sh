#!/usr/bin/env bash
# In the lab VM: one JavaScript plateau repository's tests run under the kernel observer
# (optum-observe --calls, node --jitless) and turned into an Optum trace, mapped to the
# graph of the same source as the profiler tracer maps its profiles. Needs root (optum-observe) and the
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
sudo rm -f "$OUT/js-$NAME.calls.json"
# The calls layer of the C++ observer, on every node process (the recipes start several).
sudo "$OPTUM/build/release/Core/observe/optum-observe" --calls-only --comm node --node "$NODE" > "$OUT/js-$NAME.calls.json" 2> "$OUT/js-$NAME.obs.log" &
OB=$!
sleep 3
t0=$(date +%s)
tests > "$OUT/js-$NAME.test.log" 2>&1 || echo "[$NAME] some tests failed (js-$NAME.test.log)" >&2
t1=$(date +%s)
sudo pkill -INT -P "$OB" optum-observe 2>/dev/null || true
wait "$OB" 2>/dev/null || true
"$OPTUM/build/release/Core/optum" graph "$ROOT" -q -o "$OUT/js-$NAME.graph.json"
python3 "$OPTUM/Core/observe/lang/js/js_calls_to_trace.py" "$OUT/js-$NAME.calls.json" --logs "$LOGS" --graph "$OUT/js-$NAME.graph.json" --root "$ROOT" \
  -o "$OUT/js-$NAME.obs.json" 2> "$OUT/js-$NAME.conv.log"
echo "[$NAME] done in $((t1 - t0))s: $(python3 -c "import json; d=json.load(open('$OUT/js-$NAME.obs.json')); print(len(d['calls']), 'edges;', d['stats'])")"
