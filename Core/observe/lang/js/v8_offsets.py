#!/usr/bin/env python3
"""The V8 object and frame offsets a Node binary publishes for debuggers (its v8dbg_* post-mortem
metadata), as JSON: what Core/observe/lang/js/js_calls.bt needs, read from the binary itself rather
than assumed for a V8 version.

    python3 Core/observe/lang/js/v8_offsets.py /path/to/node
"""
import json
import re
import subprocess
import sys

WANTED = {
    "shared": "v8dbg_class_JSFunction__shared__SharedFunctionInfo",
    "fp_function": "v8dbg_off_fp_function",
    "fp_bytecode_offset": "v8dbg_off_fp_bytecode_offset",
    "fp_context": "v8dbg_off_fp_context_or_frame_type",
    "function_data": "v8dbg_class_SharedFunctionInfo__function_data__Object",
    "heap_object_tag": "v8dbg_HeapObjectTag",
    "smi_shift": "v8dbg_SmiShiftSize",
}
# V8 12.4 (Node 22) stopped publishing SharedFunctionInfo's function_data: in builds with V8's sandbox it
# is split in two (trusted and untrusted). Node builds without the sandbox, where the field is unchanged:
# the one slot before name_or_scope_info (as in Node 20: 8, then 16).
FALLBACK = {"function_data": ("v8dbg_class_SharedFunctionInfo__name_or_scope_info__Tagged_Object_", -8)}
binary = sys.argv[1]
syms = {}
for line in subprocess.run(["nm", binary], capture_output=True, text=True, check=True).stdout.splitlines():
    parts = line.split()
    if len(parts) == 3 and parts[2].startswith("v8dbg_"):
        syms[parts[2]] = int(parts[0], 16)
sections = []
for line in subprocess.run(["readelf", "-SW", binary], capture_output=True, text=True, check=True).stdout.splitlines():
    m = re.match(r"\s*\[\s*\d+\]\s+(\S+)\s+\S+\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)", line)
    if m:
        sections.append((m.group(1), int(m.group(2), 16), int(m.group(3), 16), int(m.group(4), 16)))
data = open(binary, "rb")
out = {}
for key, name in WANTED.items():
    addr, adjust = syms.get(name), 0
    if addr is None and key in FALLBACK:
        addr, adjust = syms.get(FALLBACK[key][0]), FALLBACK[key][1]
    if addr is None:
        sys.exit(f"{binary}: no {name} (built without V8's post-mortem metadata?)")
    for sname, vaddr, off, size in sections:
        if vaddr <= addr < vaddr + size and sname != ".bss":
            data.seek(off + addr - vaddr)
            out[key] = int.from_bytes(data.read(4), "little", signed=True) + adjust
            break
    else:
        sys.exit(f"{binary}: {name} isn't in a section with data")
print(json.dumps(out))
