#!/usr/bin/env bash
# The made-by probe (Core/observe/made_by/made_by.bt) for the given process names, with the V8 offsets
# of a node binary (its own metadata, Core/observe/lang/js/v8_offsets.py).
#   tools/lab/made_by_probe.sh /path/to/node python3 node > /tmp/made_by.bt
# PYTHONBIN: the file holding CPython's _PyEval_EvalFrameDefault (default /usr/bin/python3.12, Ubuntu's,
# which is linked statically); a container's, through its root: /proc/<pid>/root/usr/local/lib/libpython3.12.so.1.0
set -euo pipefail
D="$(dirname "$0")"
# A container's binary (/proc/<pid>/root/...) as given: resolving it would leave the container.
case "$1" in /proc/*) NODEBIN="$1" ;; *) NODEBIN="$(readlink -f "$1")" ;; esac
O="$(python3 "$D/../../Core/observe/lang/js/v8_offsets.py" "$NODEBIN")"
shift
get() { python3 -c "import json,sys; print(json.loads(sys.argv[1])[sys.argv[2]])" "$O" "$1"; }
COMMS=$(for c in "$@"; do printf 'comm == "%s" || ' "$c"; done | sed 's/ || $//')
T="$D/../../Core/observe/made_by/made_by.bt"
stamp() { python3 "$D/made_by_stamp.py" "$D/../../Core/observe/made_by/made_by_stack.bt.in"; }
PYTHONBIN="${PYTHONBIN:-/usr/bin/python3.12}"
fill() { stamp | sed "s#/usr/bin/python3.12#$PYTHONBIN#g; s#NODEBIN#$NODEBIN#g; s#COMMS#$COMMS#; s#JS_SHARED#$(get shared)#g; s#JS_FP_FUNCTION#$(get fp_function)#g; s#JS_FP_CONTEXT#$(get fp_context)#g; s#JS_FUNCTION_DATA#$(get function_data)#g; s#JS_TAG#$(get heap_object_tag)#g"; }
sed -n '1,/^\/\/ One copy of this block/p' "$T" | sed '$d' | fill   # the header, the Python probe, connect
for sc in "sendto|\$r->si" "write|\$r->si" "writev|*(uint64 *)uptr(\$r->si)" "sendmsg|*(uint64 *)uptr(*(uint64 *)uptr(\$r->si + 16))"; do
  name=${sc%%|*} expr=${sc#*|}
  sed -n '/^\/\/ One copy of this block/,$p' "$T" | fill | sed "s#SYSCALL#$name#; s#BUFFER#$expr#"
done
# Node keep-alive: the stack at each socket.ref() on a connected socket (made_by_keepalive.bt).
echo
fill < "$D/../../Core/observe/made_by/made_by_keepalive.bt"
# TLS (MADE_BY_TLS=1): the plaintext at SSL_write, in the system's libssl and in node's own (made_by_tls.bt).
if [ -n "${MADE_BY_TLS:-}" ]; then
  echo
  fill < "$D/../../Core/observe/made_by/made_by_tls.bt" | sed "s#LIBSSL#${LIBSSL:-/usr/lib/x86_64-linux-gnu/libssl.so.3}#g"
fi
# Python asyncio (MADE_BY_ASYNCIO=1): the stack that created each task (made_by_asyncio.bt).
if [ -n "${MADE_BY_ASYNCIO:-}" ]; then
  echo
  fill < "$D/../../Core/observe/made_by/made_by_asyncio.bt"
fi
