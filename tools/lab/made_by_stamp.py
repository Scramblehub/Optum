#!/usr/bin/env python3
"""Stamp made_by.bt's STACK(MAP, KEY) lines with the stack-recording body (made_by_stack.bt.in):
standard input to standard output; and its RECORD(BYTES) lines with a write's record, printed as one
line: "MADEBY <py|js|php> pid tid time fd la lp ra rp <bytes>" (the connection's addresses $la $lp $ra $rp
set by the block)."""
import re
import sys

body = "".join(open(sys.argv[1]).readlines()[1:])
RECORD = ('if ($lang == 1) {{ printf("MADEBY py %d %d %llu %d %u %u %u %u %r\\n", pid, tid, $now, $r->di, $la, $lp, $ra, $rp, {0}); }}'
          ' else if ($lang == 3) {{ printf("MADEBY php %d %d %llu %d %u %u %u %u %r\\n", pid, tid, $now, $r->di, $la, $lp, $ra, $rp, {0}); }}'
          ' else {{ printf("MADEBY js %d %d %llu %d %u %u %u %u %r\\n", pid, tid, $now, $r->di, $la, $lp, $ra, $rp, {0}); }}')
for line in sys.stdin:
    r = re.match(r"(\s*)RECORD\((.*)\);?\s*(//.*)?$", line)
    if r:
        sys.stdout.write(r.group(1) + RECORD.format(r.group(2)) + (("  " + r.group(3)) if r.group(3) else "") + "\n")
        continue
    m = re.match(r"\s*STACK\((\S+), (\S+)\)", line)
    if not m:
        sys.stdout.write(line)
        continue
    mp, key = m.groups()
    write = mp == "@stack"
    b = body.replace("MAP", mp).replace("KEY", key)
    # A write notes its language ($lang, 1 Python, 2 JavaScript, 3 PHP) for its record, which the block prints
    # as one line (RECORD, below: the header and the bytes in one printf, so records written on several
    # CPUs at once can't interleave). A Python write also records the task running (asyncio: its
    # contextvars Context, tstate->context at +208 in CPython 3.12), which made_by_asyncio.bt matches
    # to the task's creator.
    py_write = '$lang = 1;\n      @wctx[pid, $now] = *(uint64 *)uptr(@ts[tid] + 208);'
    b = b.replace("LANG_PY", py_write if write else "")
    b = b.replace("LANG_JS", "$lang = 2;" if write else "")
    # A PHP write also notes its request's number, which joins a response (written by Apache after PHP
    # has finished, with no PHP frames) to the handler seen earlier in the same request.
    b = b.replace("LANG_PHP", "$lang = 3;\n      @wreq[pid, $now] = $q;" if write else "")
    if write:
        b = "    $lang = 0;\n" + b
    sys.stdout.write(b)

