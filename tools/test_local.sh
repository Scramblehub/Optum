#!/usr/bin/env bash
# The CI suite on this machine (.github/workflows/ci.yml): configure, build and test presets. Run it before
# pushing: GitHub Actions minutes are kept for when they're needed.
#
#   tools/test_local.sh [PRESET...]    (default: asan release)
#
# The default is asan and release. asan is the debug build with AddressSanitizer and UBSan, running the same
# tests, so a separate debug run adds nothing; release catches what only the optimiser shows. The release
# build runs while asan's tests do (the slowest part), then release's tests run alone, so no two test runs
# share the machine. Name presets to run just those, one after another (tools/test_local.sh debug).
# Logs: /tmp/optum-{build,test}-PRESET.log. Exit 1 if any preset fails to build or a test fails.
set -uo pipefail
cd "$(dirname "$0")/.."
presets=("$@")
[ ${#presets[@]} -gt 0 ] || presets=(asan release)
fail=0

build() {  # PRESET: configure and build; its log
  { cmake --preset "$1" && cmake --build --preset "$1" -j "$(nproc)"; } > "/tmp/optum-build-$1.log" 2>&1
}
built() {  # PRESET STATUS: say so if it failed
  [ "$2" -eq 0 ] && return 0
  echo "$1: build FAILED (/tmp/optum-build-$1.log)"
  fail=1
  return 1
}
tests() {  # PRESET: run its tests and report; status 1 if any failed (it may run in the background)
  if ctest --preset "$1" -j "$(nproc)" > "/tmp/optum-test-$1.log" 2>&1; then
    echo "$1: $(grep -E 'tests passed' "/tmp/optum-test-$1.log")"
  else
    echo "$1: tests FAILED: $(grep -E 'tests passed|tests failed' "/tmp/optum-test-$1.log")"
    grep -E '^\s+[0-9]+ - ' "/tmp/optum-test-$1.log" | head -20
    return 1
  fi
}

# Each preset's tests overlap the next preset's build; tests never overlap tests.
prev=""
for p in "${presets[@]}"; do
  if [ -n "$prev" ]; then
    tests "$prev" > "/tmp/optum-gate-$prev.out" &
    tpid=$!
    build "$p"; st=$?
    wait "$tpid" || fail=1
    cat "/tmp/optum-gate-$prev.out"
  else
    build "$p"; st=$?
  fi
  prev=""
  built "$p" "$st" && prev="$p"
done
if [ -n "$prev" ]; then tests "$prev" || fail=1; fi
exit $fail
