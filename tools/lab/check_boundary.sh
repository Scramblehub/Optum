#!/usr/bin/env bash
# In the lab VM (tools/lab/lab.sh run tools/lab/check_boundary.sh): calls across the native boundary in
# one Python process (tests/fixtures/observe-native-boundary): Python into a C extension, C into C, C
# back into Python, against expected.json. Needs root (bpftrace), gcc, python3-dev (3.12).
set -euo pipefail
cd "$(dirname "$0")/../.."
F="$PWD/tests/fixtures/observe-native-boundary"
W=$(mktemp -d)
cp "$F/fastmath.c" "$F/use.py" "$W/"
EXT="$W/fastmath$(python3-config --extension-suffix)"
gcc -shared -fPIC -O0 -fno-inline -g -fno-omit-frame-pointer -I/usr/include/python3.12 "$W/fastmath.c" -o "$EXT"
sed "s#EXT#$EXT#g" testco/observe/ebpf/boundary.bt > "$W/boundary.bt"
# The extension is loaded by the program: -c attaches to the child, then the probe on the .so file,
# by path, applies when it is mapped.
(cd "$W" && sudo BPFTRACE_MAX_MAP_KEYS=100000 bpftrace -q -f json -o "$W/calls.json" "$W/boundary.bt" \
   -c "/usr/bin/env PYTHONPERFSUPPORT=1 /usr/bin/python3.12 $W/use.py" > /dev/null)
# The fixture's sources are in $W (the build's DWARF names them there): judged with $W as the root.
python3 testco/observe/ebpf/boundary_to_trace.py "$W/calls.json" --ext "$EXT" --root "$W" -o "$W/edges.json"
python3 - "$W/edges.json" "$F/expected.json" <<'PY'
import json, sys
got = {(e["from"], e["to"], e["count"]) for e in json.load(open(sys.argv[1]))["edges"]}
want = {tuple(e) for e in json.load(open(sys.argv[2]))["edges"]}
ok = got == want
print(f"native boundary: {'ok' if ok else 'FAIL'} ({len(got & want)} of {len(want)} edges" + ("" if ok else f"; missing {sorted(want - got)}, extra {sorted(got - want)}") + ")")
for e in json.load(open(sys.argv[1]))["edges"]:
    print(f"   {e['from']:24} -> {e['to']:26} {e['count']}  ({e['via']})")
sys.exit(0 if ok else 1)
PY
rm -rf "$W"
