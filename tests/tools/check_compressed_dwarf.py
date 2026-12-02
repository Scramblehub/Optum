#!/usr/bin/env python3
"""The binary frontend reads compressed debug sections (SHF_COMPRESSED, zlib: Go's, and gcc's -gz):
the C fixture program built with plain and with compressed DWARF gives the same functions with the
same source ids.

    check_compressed_dwarf.py OPTUM_BINARY GCC"""
import glob
import json
import os
import subprocess
import sys
import tempfile

OPTUM, GCC = sys.argv[1], sys.argv[2]
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "fixtures", "programs", "c", "multi", "src")


def ids(flags, d):
    out = os.path.join(d, "multi" + flags.replace("=", "_").replace("-", "_"))
    os.makedirs(out)
    subprocess.run([GCC, "-O0", "-g", *flags.split(), "-o", os.path.join(out, "multi"), *glob.glob(os.path.join(SRC, "*.c"))],
                   check=True, cwd=SRC)
    g = os.path.join(d, "g.json")
    subprocess.run([OPTUM, "graph", out, "-q", "-o", g], check=True)
    return sorted(n["id"] for n in json.load(open(g))["nodes"] if n["id"].startswith("c:"))


with tempfile.TemporaryDirectory() as d:
    plain, packed = ids("", d), ids("-gz=zlib", d)
    # The compressed build really is compressed.
    sh = subprocess.run(["readelf", "-SW", os.path.join(d, "multi_gz_zlib", "multi")], capture_output=True, text=True).stdout
    compressed = any(".debug_info" in l and " C " in l for l in sh.splitlines())
ok = compressed and plain and plain == packed
print(f"compressed dwarf: {'ok' if ok else 'FAIL'} ({len(packed)} source ids from compressed debug info, {len(plain)} from plain"
      + ("" if compressed else "; the build wasn't compressed") + ")")
sys.exit(0 if ok else 1)
