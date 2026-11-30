#!/usr/bin/env bash
# In the lab VM (tools/lab/lab.sh run tools/lab/check_observe_langs.sh): the observer on the same program
# in C++, Go and Rust (the native probe, built without optimisation) and in Ruby and Java (the runtimes'
# own probes), against the expected call edges (tests/fixtures/observe-langs). Needs root (bpftrace),
# g++, go, rustc, ruby 3.2 and a JDK 21.
set -euo pipefail
cd "$(dirname "$0")/../.."
FIX=tests/fixtures/observe-langs
W=$(mktemp -d)
cp "$FIX"/prog.cpp "$FIX"/prog.rs "$FIX"/prog.rb "$FIX"/Prog.java "$W"/ && mkdir -p "$W/go" && cp "$FIX"/prog.go "$W/go/"
printf 'public class Wait { public static void main(String[] a) throws Exception { Thread.sleep(2500); Prog.main(a); } }\n' > "$W/Wait.java"
(cd "$W" && javac Prog.java Wait.java)
g++ -O0 -g -fno-inline -o "$W/cpp" "$W/prog.cpp"
(cd "$W/go" && go mod init prog >/dev/null 2>&1 && go build -gcflags="all=-N -l" -o "$W/go_prog" .)
rustc -C opt-level=0 -C debuginfo=2 -o "$W/rust" "$W/prog.rs"
status=0
LIBRUBY=$(ldd "$(readlink -f "$(command -v ruby)")" | awk '/libruby/ {print $3}')  # where ruby really loads it from (RbConfig's libdir is wrong on Debian)
LIBJVM=$(find /usr/lib/jvm -name libjvm.so | head -1)
for l in cpp go rust ruby java; do
  case $l in
    ruby|java)
      # The runtimes' probes are switched on per process: attach to it (-p) while it waits to start.
      if [[ $l == ruby ]]; then
        tools/lab/usdt_probe.sh RUBY "$LIBRUBY" > "$W/$l.bt"
        RUBYOPT=-r$PWD/Core/observe/lang/usdt/ruby_probes_on.rb ruby -e "sleep 2.5; load '$W/prog.rb'" > /dev/null & P=$!
      else
        tools/lab/usdt_probe.sh JAVA "$LIBJVM" > "$W/$l.bt"
        java -XX:+DTraceMethodProbes -cp "$W" Wait > /dev/null & P=$!
      fi
      sleep 1
      sudo BPFTRACE_MAX_STRLEN=64 timeout 30 bpftrace -q -f json -o "$W/$l.json" -p "$P" "$W/$l.bt" > /dev/null 2>&1 || true
      wait "$P"
      python3 Core/observe/lang/usdt/usdt_calls_to_trace.py "$W/$l.json" --runtime "$l" --root "$W" -o "$W/$l.trace.json" ;;
    *)
      B="$W/$l"; [[ $l == go ]] && B="$W/go_prog"
      tools/lab/native_probe.sh "$B" > "$W/$l.bt"
      sudo BPFTRACE_MAX_MAP_KEYS=1000000 bpftrace -q -f json -o "$W/$l.json" "$W/$l.bt" -c "$B" > /dev/null
      python3 Core/observe/lang/native/native_calls_to_trace.py "$W/$l.json" --binary "$B" --root "$W" --prefix "$l" -o "$W/$l.trace.json" 2>/dev/null ;;
  esac
  python3 - "$W/$l.trace.json" "$FIX/expected.json" "$l" <<'PY' || status=1
import json, re, sys
trace, expected, lang = json.load(open(sys.argv[1])), json.load(open(sys.argv[2])), sys.argv[3]
def short(node):
    if node == "<top>":
        return node
    if node.startswith("java:"):
        return node[5:].replace("Prog.", "")
    if node.startswith("rb:"):
        cls, meth = node.split("#")[1:3]
        return meth if cls == "Object" else cls + "#" + meth
    n = node.split("#", 1)[1].split("(")[0]
    n = re.sub(r"^<(\w+::)?(\w+) as (\w+::)?\w+>::", r"\2.", n)          # Rust: <prog::Twice as prog::Op>::apply
    n = re.sub(r"^(main|prog)(\.|::)", "", n).replace("::", ".")
    return n.replace("(*Twice)", "Twice")
got = {(short(c["from"]), short(c["to"]), c["count"]) for c in trace["calls"]}
if lang == "java":  # the launcher started before the observer attached: its frame is <top>
    got = {e for e in got if e[0] != "<top>"}
want = {tuple(x) for x in expected["common"] + expected["extra"][lang]}
names = expected["names"][lang]
want = {(names.get(a, a), names.get(b, b), n) for a, b, n in want}
print(f"{lang}: {'ok' if got == want else 'FAIL'} ({len(got & want)} of {len(want)} edges" + (f"; missing {sorted(want - got)}, extra {sorted(got - want)})" if got != want else ")"))
sys.exit(0 if got == want else 1)
PY
done
rm -rf "$W"
exit $status
