#!/usr/bin/env python3
"""The C functions a Python extension module exposes, named by the Python names they're registered
under, read from the .so itself: no debug information, no symbols needed (packaged extensions are
stripped: psycopg2's _psycopg exports 8 functions and none of its methods).

Every function Python can call in an extension is in a method table: PyMethodDef entries of
{ml_name, ml_meth, ml_flags, ml_doc}, 32 bytes each, ended by a null entry. In a shared library the
pointers are relocations (R_X86_64_RELATIVE: their addend is the target address), so the tables are
found from the relocation table: an entry whose first word points at a string and whose second
points into .text. The owner of each table, to name methods by their class:
  - a type object (PyTypeObject, CPython 3.12 layout: tp_name at +24, tp_methods at +232):
    "psycopg2.extensions.cursor.execute";
  - a module definition (PyModuleDef: m_name at +40, m_methods at +64): "_psycopg.connect";
  - neither found: the bare method name.

    python3 ext_methods.py path/to/module.so       # JSON: {address (hex, in the file): name}
"""
import json
import re
import subprocess
import sys


def read_elf(path):
    sections = []
    for line in subprocess.run(["readelf", "-SW", path], capture_output=True, text=True, check=True).stdout.splitlines():
        m = re.match(r"\s*\[\s*\d+\]\s+(\S+)\s+(\S+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)", line)
        if m:
            sections.append({"name": m.group(1), "type": m.group(2), "addr": int(m.group(3), 16), "off": int(m.group(4), 16),
                             "size": int(m.group(5), 16)})
    relocs = {}  # where (an address in the file's image) -> the address it points at
    for line in subprocess.run(["readelf", "-rW", path], capture_output=True, text=True, check=True).stdout.splitlines():
        m = re.match(r"\s*([0-9a-f]+)\s+[0-9a-f]+\s+R_X86_64_RELATIVE\s+([0-9a-f]+)", line)
        if m:
            relocs[int(m.group(1), 16)] = int(m.group(2), 16)
    return sections, relocs


def methods(path):
    sections, relocs = read_elf(path)
    data = open(path, "rb").read()

    def section_of(addr):
        for s in sections:
            if s["addr"] <= addr < s["addr"] + s["size"] and s["type"] != "NOBITS":
                return s
        return None

    def string(addr):
        s = section_of(addr)
        if not s:
            return None
        off = s["off"] + addr - s["addr"]
        end = data.find(b"\0", off, off + 200)
        try:
            text = data[off:end].decode("ascii") if end > off else None
        except UnicodeDecodeError:
            return None
        return text if text and text.isprintable() else None

    text = next((s for s in sections if s["name"] == ".text"), None)
    in_text = lambda a: text and text["addr"] <= a < text["addr"] + text["size"]  # noqa: E731

    # Method tables: runs of 32-byte entries {name string, function in .text, flags, doc}.
    tables, names = {}, {}
    for where in sorted(relocs):
        if where in names or (where - 32) in names:
            continue
        start, entries = where, []
        while True:
            name, fn = string(relocs.get(where, -1)), relocs.get(where + 8)
            if not name or fn is None or not in_text(fn) or not re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", name):
                break
            entries.append((name, fn))
            names[where] = name
            where += 32
        if entries:
            tables[start] = entries

    # The tables' owners: type objects (tp_methods at +232, tp_name at +24) and module definitions
    # (m_methods at +64, m_name at +40), each a relocation pointing at the table's start.
    owner = {}
    for where, target in relocs.items():
        if target in tables:
            tp_name = string(relocs.get(where - 232 + 24, -1))
            m_name = string(relocs.get(where - 64 + 40, -1))
            owner[target] = tp_name or m_name or owner.get(target)
    out = {}
    for start, entries in tables.items():
        prefix = owner.get(start)
        for name, fn in entries:
            out.setdefault(fn, f"{prefix}.{name}" if prefix else name)
    return out


if __name__ == "__main__":
    print(json.dumps({hex(a): n for a, n in sorted(methods(sys.argv[1]).items())}, indent=1))
