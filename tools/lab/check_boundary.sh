#!/usr/bin/env bash
# In the lab VM (tools/lab/lab.sh run tools/lab/check_boundary.sh): calls across the native boundary in
# one Python process (tests/fixtures/observe-native-boundary): Python into a C extension, C into C, C
# back into Python, against expected.json; then a real, stripped extension (psycopg2's _psycopg),
# probed and named through its method tables. Needs root (bpftrace), gcc, python3-dev (3.12), psycopg2.
set -euo pipefail
cd "$(dirname "$0")/../.."
F="$PWD/tests/fixtures/observe-native-boundary"
W=$(mktemp -d)
cp "$F/fastmath.c" "$F/use.py" "$W/"
EXT="$W/fastmath$(python3-config --extension-suffix)"
gcc -shared -fPIC -O0 -fno-inline -g -fno-omit-frame-pointer -I/usr/include/python3.12 "$W/fastmath.c" -o "$EXT"
status=0
# run NAME SCRIPT EXT ROOT EXPECTED: the program under the probe, its edges against the expected ones.
run() {
  tools/lab/boundary_probe.sh "$3" > "$W/$1.bt"
  # --unsafe: a stripped extension is probed by address, where bpftrace can't check instruction
  # boundaries; the addresses are method-table entries, functions' first instructions.
  (cd "$4" && sudo BPFTRACE_MAX_MAP_KEYS=100000 bpftrace --unsafe -q -f json -o "$W/$1.json" "$W/$1.bt" \
     -c "/usr/bin/env PYTHONPERFSUPPORT=1 /usr/bin/python3.12 $2" > /dev/null 2>&1)
  python3 Core/observe/lang/c_ext/boundary_to_trace.py "$W/$1.json" --ext "$3" --root "$4" -o "$W/$1.edges.json"
  python3 - "$W/$1.edges.json" "$5" "$1" <<'PY' || status=1
import json, sys
got = {(e["from"], e["to"], e["count"]) for e in json.load(open(sys.argv[1]))["edges"]}
want = {tuple(e) for e in json.load(open(sys.argv[2]))["edges"]}
ok = got == want
print(f"native boundary, {sys.argv[3]}: {'ok' if ok else 'FAIL'} ({len(got & want)} of {len(want)} edges" + ("" if ok else f"; missing {sorted(want - got)}, extra {sorted(got - want)}") + ")")
for e in json.load(open(sys.argv[1]))["edges"]:
    print(f"   {e['from']:48} -> {e['to']:50} {e['count']}  ({e['via']})")
sys.exit(0 if ok else 1)
PY
}
# The fixture's sources are in $W (the build's DWARF names them there): judged with $W as the root.
run fastmath "$W/use.py" "$EXT" "$W" "$F/expected.json"
# A real, stripped extension: psycopg2's packaged _psycopg (needs Postgres: database shopx, user lab).
mkdir -p "$W/psy" && cp "$F/psycopg2/db.py" "$W/psy/"
run psycopg2 "$W/psy/db.py" "$(python3 -c 'import psycopg2._psycopg as m; print(m.__file__)')" "$W/psy" "$F/psycopg2/expected.json"
rm -rf "$W"
exit $status
