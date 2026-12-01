#!/usr/bin/env bash
# The managed-runtime call probe (Core/observe/lang/usdt/usdt_calls.bt) for one runtime: its header, then
# its part (RUBY or JAVA) with the runtime library's path filled in.
#   tools/lab/usdt_probe.sh RUBY /lib/x86_64-linux-gnu/libruby-3.2.so.3.2 > /tmp/ruby.bt
set -euo pipefail
T="$(dirname "$0")/../../Core/observe/lang/usdt/usdt_calls.bt"
grep -vE '^//(RUBY|JAVA) ' "$T"
grep -E "^//$1 " "$T" | sed "s#^//$1 ##; s#RUNTIME#$(readlink -f "$2")#"
