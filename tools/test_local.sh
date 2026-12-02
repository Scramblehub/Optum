#!/usr/bin/env bash
# The CI suite on this machine (.github/workflows/ci.yml): configure, build and test the debug, asan
# and release presets. Run it before pushing: GitHub Actions minutes are kept for when they're needed.
#   tools/test_local.sh [PRESET...]    (default: debug asan release)
# Logs: /tmp/optum-{build,test}-PRESET.log. Exit 1 if any preset fails to build or a test fails.
set -uo pipefail
cd "$(dirname "$0")/.."
presets=("$@")
[ ${#presets[@]} -gt 0 ] || presets=(debug asan release)
fail=0
for p in "${presets[@]}"; do
  if ! { cmake --preset "$p" && cmake --build --preset "$p" -j "$(nproc)"; } > "/tmp/optum-build-$p.log" 2>&1; then
    echo "$p: build FAILED (/tmp/optum-build-$p.log)"
    fail=1
    continue
  fi
  if ctest --preset "$p" -j "$(nproc)" > "/tmp/optum-test-$p.log" 2>&1; then
    echo "$p: $(grep -E 'tests passed' "/tmp/optum-test-$p.log")"
  else
    echo "$p: tests FAILED: $(grep -E 'tests passed|tests failed' "/tmp/optum-test-$p.log")"
    grep -E '^\s+[0-9]+ - ' "/tmp/optum-test-$p.log" | head -20
    fail=1
  fi
done
exit $fail
