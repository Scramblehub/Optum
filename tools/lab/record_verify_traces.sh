#!/usr/bin/env bash
# In the lab VM: record the Python verify samples' traces with the observer (optum-observe --calls)
# into tests/fixtures/programs/python/<sample>/observed.trace.json, which CI's verify tests read (CI
# has no root to observe with). Re-run when a sample program changes, and commit the traces.
set -euo pipefail
cd "$(dirname "$0")/../.."
FX=tests/fixtures/programs/python
W=$(mktemp -d)
for c in basic_calls:app.py classes:shapes.py imports:main.py sql_store:store.py dynamic:plugins.py shadowing:main.py flows:flows.py; do
  n=${c%%:*} s=${c#*:}
  sudo build/release/Core/observe/optum-observe --calls-only -- /usr/bin/env PYTHONPERFSUPPORT=1 python3 "$PWD/$FX/$n/$s" > "$W/$n.jsonl" 2> /dev/null
  python3 Core/observe/lang/python/py_calls_to_trace.py "$W/$n.jsonl" --root "$PWD/$FX/$n" -o "$W/$n.json" 2> /dev/null
  python3 - "$W/$n.json" "$FX/$n" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
d["source"] = sys.argv[2]
d["recorded"] = ("optum-observe --calls-only -- env PYTHONPERFSUPPORT=1 python3 (CPython 3.12, lab VM), then py_calls_to_trace.py; "
                 "re-record with tools/lab/record_verify_traces.sh when the program changes")
json.dump(d, open(sys.argv[2] + "/observed.trace.json", "w"), indent=1)
print(sys.argv[2], len(d["calls"]), "calls")
PY
done
rm -rf "$W"
