#!/usr/bin/env python3
"""Stamp made_by.bt's STACK(MAP, KEY) lines with the stack-recording body (made_by_stack.bt.in):
standard input to standard output. Writes (MAP @stack) also print their record's header."""
import re
import sys

body = "".join(open(sys.argv[1]).readlines()[1:])
for line in sys.stdin:
    m = re.match(r"\s*STACK\((\S+), (\S+)\)", line)
    if not m:
        sys.stdout.write(line)
        continue
    mp, key = m.groups()
    write = mp == "@stack"
    b = body.replace("MAP", mp).replace("KEY", key)
    # Every write's header carries its connection's addresses ($la $lp $ra $rp, set by the block); a
    # Python write also records the task running (asyncio: its contextvars Context, tstate->context at
    # +208 in CPython 3.12), which made_by_asyncio.bt matches to the task's creator.
    head = 'printf("MADEBY {} %d %d %llu %d %u %u %u %u ", pid, tid, $now, $r->di, $la, $lp, $ra, $rp);'
    py_write = head.format("py") + '\n      @wctx[pid, $now] = *(uint64 *)uptr(@ts[tid] + 208);'
    b = b.replace("LANG_PY", py_write if write else "")
    b = b.replace("LANG_JS", head.format("js") if write else "")
    sys.stdout.write(b)
