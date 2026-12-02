#!/usr/bin/env bash
# In the lab VM: the Python verify samples (tests/fixtures/programs/python) run under the calls
# layer of the C++ observer (optum-observe --calls-only -- CMD) and under the bpftrace probe
# (py_calls.bt), both converted by py_calls_to_trace.py; the two traces compared edge by edge, and
# each checked with optum verify against the static graph.
set -euo pipefail
cd "$(dirname "$0")/../.."
FX="$PWD/tests/fixtures/programs/python"
W=$(mktemp -d)
for c in basic_calls:app.py classes:shapes.py imports:main.py sql_store:store.py dynamic:plugins.py shadowing:main.py flows:flows.py; do
  n=${c%%:*} s=${c#*:}
  sudo build/release/Core/observe/optum-observe --calls-only -- /usr/bin/env PYTHONPERFSUPPORT=1 python3 "$FX/$n/$s" > "$W/$n.obs.jsonl" 2> /dev/null || true
  sudo BPFTRACE_MAX_STRLEN=120 bpftrace -q -f json -o "$W/$n.bt.json" Core/observe/lang/python/py_calls.bt \
    -c "setpriv --reuid=$(id -u) --regid=$(id -g) --init-groups /usr/bin/env PYTHONPERFSUPPORT=1 python3 $FX/$n/$s" > /dev/null 2>&1 || true
  python3 Core/observe/lang/python/py_calls_to_trace.py "$W/$n.obs.jsonl" --root "$FX/$n" -o "$W/$n.obs.json" 2> /dev/null
  python3 Core/observe/lang/python/py_calls_to_trace.py "$W/$n.bt.json" --root "$FX/$n" -o "$W/$n.bt.json.trace" 2> /dev/null
  build/release/Core/optum graph "$FX/$n" -q -o "$W/$n.graph.json"
  r=$(build/release/Core/optum verify "$W/$n.graph.json" "$W/$n.obs.json" --json | python3 -c "import json,sys; print(json.load(sys.stdin).get('recall'))")
  python3 - "$W/$n.obs.json" "$W/$n.bt.json.trace" "$n" "$r" <<'PY'
import json, sys
o = {(c["from"], c["to"]): c["count"] for c in json.load(open(sys.argv[1]))["calls"]}
b = {(c["from"], c["to"]): c["count"] for c in json.load(open(sys.argv[2]))["calls"]}
print(f"{sys.argv[3]}: observer {len(o)} edges, bpftrace {len(b)}, {'same' if o == b else 'DIFFERENT'}; verify recall {sys.argv[4]}")
for k in sorted(set(o) | set(b)):
    if o.get(k) != b.get(k):
        print("   ", k, o.get(k), b.get(k))
PY
done
rm -rf "$W"
