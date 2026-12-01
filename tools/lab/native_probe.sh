#!/usr/bin/env bash
# The native call probe (testco/observe/ebpf/native_calls.bt) for one or more binaries: the comment
# header once, then one probe block per binary, numbered in the order given (the converter's --binary order).
set -euo pipefail
T="$(dirname "$0")/../../testco/observe/ebpf/native_calls.bt"
sed -n '/^uprobe:/,$!p' "$T"
i=0
for b in "$@"; do
  sed -n '/^uprobe:/,$p' "$T" | sed "s#BINARY#$(readlink -f "$b")#; s#IDX#$i#"
  i=$((i + 1))
done
