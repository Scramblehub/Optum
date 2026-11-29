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
    b = b.replace("LANG_PY", 'printf("MADEBY py %d %d %llu %d ", pid, tid, $now, $r->di);' if write else "")
    b = b.replace("LANG_JS", 'printf("MADEBY js %d %d %llu %d ", pid, tid, $now, $r->di);' if write else "")
    sys.stdout.write(b)
