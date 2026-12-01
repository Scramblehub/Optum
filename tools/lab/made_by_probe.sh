#!/usr/bin/env bash
# The made-by probe (Core/observe/made_by/made_by.bt) for the given process names, with the V8 offsets
# of a node binary (its own metadata, Core/observe/lang/js/v8_offsets.py).
#   tools/lab/made_by_probe.sh /path/to/node python3 node > /tmp/made_by.bt
# PYTHONBIN: the file holding CPython's _PyEval_EvalFrameDefault (default /usr/bin/python3.12, Ubuntu's,
# which is linked statically); a container's, through its root: /proc/<pid>/root/usr/local/lib/libpython3.12.so.1.0
# PHPROOTS: roots holding a PHP build (mod_php) to name PHP functions, e.g. "/proc/<pid>/root ..." (add
# apache2 to the process names); each build's offsets from its own headers (Core/observe/lang/php/php_offsets.py).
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
# PHP: the stack body's offsets, the same in every build given (checked); 0 with none (the PHP branch
# never runs: @eg is set only by made_by_php.bt).
PHPO=()
for r in ${PHPROOTS:-}; do PHPO+=("$(python3 "$D/../../Core/observe/lang/php/php_offsets.py" "$r")"); done
php() {  # php KEY: the stack body's offset KEY, equal across the builds
  [ ${#PHPO[@]} -eq 0 ] && { echo 0; return; }
  python3 -c "import json,sys; v={json.loads(o)[sys.argv[1]] for o in sys.argv[2:]}; assert len(v)==1, sys.argv[1]+' differs between PHP builds'; print(v.pop())" "$1" "${PHPO[@]}"
}
PHPSED="s#PHP_ED_FUNC#$(php ed_func)#g; s#PHP_ED_PREV#$(php ed_prev)#g; s#PHP_FN_TYPE#$(php fn_type)#g; s#PHP_USER_FUNCTION#$(php user_function)#g; s#PHP_FN_NAME#$(php fn_name)#g; s#PHP_FN_SCOPE#$(php fn_scope)#g; s#PHP_CE_NAME#$(php ce_name)#g; s#PHP_STR_VAL#$(php str_val)#g"
fill() { stamp | sed "$PHPSED" | sed "s#/usr/bin/python3.12#$PYTHONBIN#g; s#NODEBIN#$NODEBIN#g; s#COMMS#$COMMS#; s#JS_SHARED#$(get shared)#g; s#JS_FP_FUNCTION#$(get fp_function)#g; s#JS_FP_CONTEXT#$(get fp_context)#g; s#JS_FUNCTION_DATA#$(get function_data)#g; s#JS_TAG#$(get heap_object_tag)#g"; }
sed -n '1,/^\/\/ One copy of this block/p' "$T" | sed '$d' | fill   # the header, the Python probe, connect
for sc in "sendto|\$r->si" "write|\$r->si" "writev|*(uint64 *)uptr(\$r->si)" "sendmsg|*(uint64 *)uptr(*(uint64 *)uptr(\$r->si + 16))"; do
  name=${sc%%|*} expr=${sc#*|}
  sed -n '/^\/\/ One copy of this block/,$p' "$T" | fill | sed "s#SYSCALL#$name#; s#BUFFER#$expr#"
done
# PHP: each build's executor globals (made_by_php.bt).
b=0
for o in "${PHPO[@]}"; do
  g() { python3 -c "import json,sys; print(json.loads(sys.argv[1])[sys.argv[2]])" "$o" "$1"; }
  echo
  sed "s#PHPLIB#$(g lib)#; s#COMMS#$COMMS#; s#PHP_REQUEST_STARTUP#$(g request_startup)#; s#PHP_EXECUTOR_GLOBALS#$(g executor_globals)#; s#PHP_EG_CURRENT_EXECUTE_DATA#$(g eg_current_execute_data)#; s#PHP_FN_FILENAME#$(g fn_filename)#; s#PHP_BUILD#$b#" \
    "$D/../../Core/observe/lang/php/made_by_php.bt"
  b=$((b + 1))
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
