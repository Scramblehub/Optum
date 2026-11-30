#!/usr/bin/env bash
# The native-boundary probe (Core/observe/lang/c_ext/boundary.bt) for one extension module. With symbols
# (a debug build), every function of the .so is probed (EXT:*); a stripped one (a packaged wheel) is
# probed at the functions its method tables register (Core/observe/lang/c_ext/ext_methods.py), by address.
#   tools/lab/boundary_probe.sh path/to/module.so > /tmp/boundary.bt
set -euo pipefail
D="$(dirname "$0")"
EXT="$(readlink -f "$1")"
T="$D/../../Core/observe/lang/c_ext/boundary.bt"
if [ "$(nm --defined-only "$EXT" 2>/dev/null | grep -c ' [tT] ')" -gt 0 ]; then
  sed "s#EXT#$EXT#g" "$T"
else
  ADDRS=$(python3 "$D/../../Core/observe/lang/c_ext/ext_methods.py" "$EXT" | python3 -c "import json,sys; print(' '.join(json.load(sys.stdin)))")
  [ -n "$ADDRS" ] || { echo "$EXT: no symbols and no method tables found" >&2; exit 2; }
  ENTRIES=$(for a in $ADDRS; do printf 'uprobe:%s:%s,\n' "$EXT" "$a"; done | sed '$ s/,$//')
  RETURNS=$(for a in $ADDRS; do printf 'uretprobe:%s:%s,\n' "$EXT" "$a"; done | sed '$ s/,$//')
  python3 - "$T" "$ENTRIES" "$RETURNS" <<'PY'
import sys
t, entries, returns = sys.argv[1:]
s = open(t).read().replace("uprobe:EXT:*", entries).replace("uretprobe:EXT:*", returns)
sys.stdout.write(s)
PY
fi
