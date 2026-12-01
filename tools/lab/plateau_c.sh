#!/usr/bin/env bash
# In the lab VM: one C plateau repository built without optimisation or inlining, its tests run while
# the native observer (Core/observe/lang/native/native_calls.bt) probes every function of the binaries its
# code ends up in, and the counts turned into an Optum trace. Needs root (bpftrace).
#
#   tools/lab/plateau_c.sh NAME        NAME: the checkout in ~/repos/NAME (lua zstd libyaml libuv mbedtls jansson)
# Writes ~/results/c-NAME.obs.json (the trace) and c-NAME.{build,test,bt,conv}.log.
set -euo pipefail
NAME=$1
OPTUM="$(cd "$(dirname "$0")/../.." && pwd)"
REPO="$HOME/repos/$NAME" OUT="$HOME/results"
CF="-O0 -g -fno-inline -fno-omit-frame-pointer"
mkdir -p "$OUT"
cd "$REPO"
log() { echo "[$NAME] $*" >&2; }

# Each repository: how to build it, the binaries holding its code, and how to run its tests.
case "$NAME" in
  jansson|libyaml)
    build() { cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS="$CF" -DBUILD_SHARED_LIBS=ON -DJANSSON_BUILD_SHARED_LIBS=ON \
                -DJANSSON_BUILD_DOCS=OFF -DBUILD_TESTING=ON && cmake --build build -j 8; }
    binaries() { find build -name "lib*.so*" -type f; }
    tests() {
      ctest --test-dir build -j 4
      # libyaml's own tests are three; its tools over its example documents exercise the rest.
      if [[ -d examples ]]; then
        for f in examples/*.yaml; do
          for t in run-scanner run-parser run-loader run-emitter run-dumper; do [[ -x build/$t ]] && build/$t "$f" > /dev/null || true; done
        done
      fi
    } ;;
  libuv)
    build() { cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS="$CF" -DLIBUV_BUILD_TESTS=ON && cmake --build build -j 8; }
    binaries() { find build -name "libuv.so.*" -type f; }
    tests() { (cd build && ./uv_run_tests); } ;;
  mbedtls)
    build() { cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS="$CF" -DUSE_SHARED_MBEDTLS_LIBRARY=On \
                -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=On && cmake --build build -j 8; }
    binaries() { find build/library -name "libmbed*.so.*" -type f; }
    tests() { ctest --test-dir build -j 4; } ;;
  lua)
    build() { make -j 8 MYCFLAGS="$CF" MYLDFLAGS="-g" 2>&1; }
    binaries() { echo lua; }
    tests() { (cd testes && ../lua -e"_U=true" all.lua); } ;;
  zstd)
    build() { make -C programs -j 8 zstd CFLAGS="$CF" && make -C tests -j 8 datagen CFLAGS="$CF"; }
    binaries() { echo programs/zstd; }
    tests() { (cd tests && ZSTD_BIN="$REPO/programs/zstd" DATAGEN_BIN="$REPO/tests/datagen" ./playTests.sh); } ;;
  *) echo "no recipe for $NAME" >&2; exit 2 ;;
esac

log "build"
build > "$OUT/c-$NAME.build.log" 2>&1
mapfile -t BINS < <(binaries)
log "binaries: ${BINS[*]}"
"$OPTUM/tools/lab/native_probe.sh" "${BINS[@]}" > "$OUT/c-$NAME.bt"
sudo rm -f "$OUT/c-$NAME.calls.json"
# Not with -c: bpftrace would then probe that one process only, and test suites start many.
sudo BPFTRACE_MAX_MAP_KEYS=4000000 bpftrace -q -f json -o "$OUT/c-$NAME.calls.json" "$OUT/c-$NAME.bt" 2> "$OUT/c-$NAME.bt.log" &
BT=$!
for _ in $(seq 1 60); do sudo grep -q . /sys/kernel/debug/tracing/uprobe_events 2>/dev/null && break; sleep 1; done
sleep 3
log "tests"
t0=$(date +%s)
tests > "$OUT/c-$NAME.test.log" 2>&1 || log "some tests failed (see c-$NAME.test.log)"
t1=$(date +%s)
sudo pkill -INT -P "$BT" bpftrace 2>/dev/null || sudo kill -INT "$(pgrep -n -x bpftrace)" 2>/dev/null || true
wait "$BT" 2>/dev/null || true
args=()
for b in "${BINS[@]}"; do args+=(--binary "$(readlink -f "$b")"); done
python3 "$OPTUM/Core/observe/lang/native/native_calls_to_trace.py" "$OUT/c-$NAME.calls.json" "${args[@]}" --root "$REPO" -o "$OUT/c-$NAME.obs.json" 2> "$OUT/c-$NAME.conv.log"
log "done in $((t1 - t0))s: $(python3 -c "import json; d=json.load(open('$OUT/c-$NAME.obs.json')); print(len(d['calls']), 'edges;', d['stats'])")"
