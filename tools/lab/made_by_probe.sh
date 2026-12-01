#!/usr/bin/env bash
# The made-by probe (testco/observe/ebpf/made_by.bt) for the given process names, with the V8 offsets
# of a node binary (its own metadata, tools/lab/v8_offsets.py).
#   tools/lab/made_by_probe.sh /path/to/node python3 node > /tmp/made_by.bt
set -euo pipefail
D="$(dirname "$0")"
NODEBIN="$(readlink -f "$1")"
O="$(python3 "$D/v8_offsets.py" "$NODEBIN")"
shift
get() { python3 -c "import json,sys; print(json.loads(sys.argv[1])[sys.argv[2]])" "$O" "$1"; }
COMMS=$(for c in "$@"; do printf 'comm == "%s" || ' "$c"; done | sed 's/ || $//')
T="$D/../../testco/observe/ebpf/made_by.bt"
stamp() { python3 "$D/made_by_stamp.py" "$D/../../testco/observe/ebpf/made_by_stack.bt.in"; }
fill() { stamp | sed "s#NODEBIN#$NODEBIN#g; s#COMMS#$COMMS#; s#JS_SHARED#$(get shared)#g; s#JS_FP_FUNCTION#$(get fp_function)#g; s#JS_FP_CONTEXT#$(get fp_context)#g; s#JS_FUNCTION_DATA#$(get function_data)#g; s#JS_TAG#$(get heap_object_tag)#g"; }
sed -n '1,/^\/\/ One copy of this block/p' "$T" | sed '$d' | fill   # the header, the Python probe, connect
for sc in "sendto|\$r->si" "write|\$r->si" "writev|*(uint64 *)uptr(\$r->si)" "sendmsg|*(uint64 *)uptr(*(uint64 *)uptr(\$r->si + 16))"; do
  name=${sc%%|*} expr=${sc#*|}
  sed -n '/^\/\/ One copy of this block/,$p' "$T" | fill | sed "s#SYSCALL#$name#; s#BUFFER#$expr#"
done
