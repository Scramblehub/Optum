#!/usr/bin/env bash
# The JavaScript call probe (Core/observe/lang/js/js_calls.bt) for one node binary: its path and the V8
# offsets its own metadata gives (Core/observe/lang/js/v8_offsets.py) filled in.
#   tools/lab/js_probe.sh /path/to/node > /tmp/js.bt
set -euo pipefail
D="$(dirname "$0")"
N="$(readlink -f "$1")"
O="$(python3 "$D/../../Core/observe/lang/js/v8_offsets.py" "$N")"
get() { python3 -c "import json,sys; print(json.loads(sys.argv[1])[sys.argv[2]])" "$O" "$1"; }
sed "s#NODE#$N#; s#SHARED#$(get shared)#g; s#FP_FUNCTION#$(get fp_function)#g; s#TAG#$(get heap_object_tag)#g; s#FP_CONTEXT#$(get fp_context)#g; s#FUNCTION_DATA#$(get function_data)#g" "$D/../../Core/observe/lang/js/js_calls.bt"
