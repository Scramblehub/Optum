#!/usr/bin/env bash
# In the lab VM (tools/lab/lab.sh run tools/lab/check_observe_langs.sh): the native observer on the same
# program in C++, Go and Rust (tests/fixtures/observe-langs), built without optimisation, against the
# expected call edges. Needs root (bpftrace), g++, go and rustc.
set -euo pipefail
cd "$(dirname "$0")/../.."
FIX=tests/fixtures/observe-langs
W=$(mktemp -d)
cp "$FIX"/prog.cpp "$FIX"/prog.rs "$W"/ && mkdir -p "$W/go" && cp "$FIX"/prog.go "$W/go/"
g++ -O0 -g -fno-inline -o "$W/cpp" "$W/prog.cpp"
(cd "$W/go" && go mod init prog >/dev/null 2>&1 && go build -gcflags="all=-N -l" -o "$W/go_prog" .)
rustc -C opt-level=0 -C debuginfo=2 -o "$W/rust" "$W/prog.rs"
status=0
for l in cpp go rust; do
  B="$W/$l"; [[ $l == go ]] && B="$W/go_prog"
  sed "s#BINARY#$B#" testco/observe/ebpf/native_calls.bt > "$W/$l.bt"
  sudo BPFTRACE_MAX_MAP_KEYS=1000000 bpftrace -q -f json -o "$W/$l.json" "$W/$l.bt" -c "$B" > /dev/null
  python3 testco/observe/ebpf/native_calls_to_trace.py "$W/$l.json" --binary "$B" --root "$W" --prefix "$l" -o "$W/$l.trace.json" 2>/dev/null
  python3 - "$W/$l.trace.json" "$FIX/expected.json" "$l" <<'PY' || status=1
import json, re, sys
trace, expected, lang = json.load(open(sys.argv[1])), json.load(open(sys.argv[2])), sys.argv[3]
def short(node):
    n = node.split("#", 1)[1].split("(")[0]
    n = re.sub(r"^<(\w+::)?(\w+) as (\w+::)?\w+>::", r"\2.", n)          # Rust: <prog::Twice as prog::Op>::apply
    n = re.sub(r"^(main|prog)(\.|::)", "", n).replace("::", ".")
    return n.replace("(*Twice)", "Twice")
got = {(short(c["from"]), short(c["to"]), c["count"]) for c in trace["calls"]}
want = {tuple(x) for x in expected["common"] + expected["extra"][lang]}
names = expected["names"][lang]
want = {(names.get(a, a), names.get(b, b), n) for a, b, n in want}
print(f"{lang}: {'ok' if got == want else 'FAIL'} ({len(got & want)} of {len(want)} edges" + (f"; missing {sorted(want - got)}, extra {sorted(got - want)})" if got != want else ")"))
sys.exit(0 if got == want else 1)
PY
done
rm -rf "$W"
exit $status
