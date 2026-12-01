#!/usr/bin/env python3
"""boundary.bt's counts (bpftrace -f json) into edges across the native boundary: Python into a C
extension, C into C, and C back into Python, named as Optum's frontends name them (py:module.qualname,
c:<file>#function), edges marked "native boundary" where they cross it.

    python3 boundary_to_trace.py calls.json --ext fastmath.so --root DIR -o edges.json
"""
import argparse
import bisect
import collections
import json
import os
import re
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.join(_HERE, "..", "native"))  # native_calls_to_trace
from native_calls_to_trace import symbols  # noqa: E402
from ext_methods import methods  # noqa: E402


def package_base(root):
    base = os.path.realpath(root)
    while os.path.exists(os.path.join(base, "__init__.py")) and os.path.dirname(base) != base:
        base = os.path.dirname(base)
    return base


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("calls")
    ap.add_argument("--ext", required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args()
    root = os.path.realpath(a.root)
    base = package_base(root)
    m = {}
    for line in open(a.calls):
        line = line.strip()
        if line:
            d = json.loads(line)
            if d.get("type") == "map":
                m.update(d["data"])
    pyq, pyf = m.get("@pyq", {}), m.get("@pyf", {})
    syms = symbols(a.ext)
    # A stripped extension (a packaged wheel): its functions named by the Python names its method
    # tables register them under (ext_methods.py), as c:<module file>#<Python name>. No sizes, so a
    # caller inside it can't be placed: only the crossings are kept.
    stripped = not syms
    if stripped:
        syms = [(addr, 0, name, "") for addr, name in sorted(methods(a.ext).items())]
    starts = [s[0] for s in syms]
    by_start = {s[0]: s for s in syms}
    ext_file = os.path.basename(a.ext).split(".")[0]

    # The extension's load offset: page-aligned, the one most probed addresses agree on.
    votes = collections.Counter()
    for k, n in m.get("@entry", {}).items():
        ip = int(k.split(",")[0])
        for s in starts:
            if ip - s >= 0 and (ip - s) % 4096 == 0:
                votes[ip - s] += n
    bias = votes.most_common(1)[0][0] if votes else 0

    def c_node(sym):
        if sym and stripped:
            return f"c:{ext_file}#{sym[2]}"
        f = os.path.realpath(sym[3]) if sym and sym[3] else ""
        return f"c:{os.path.relpath(f, root)}#{sym[2]}" if f.startswith(root + os.sep) else None

    def containing(addr):
        k = bisect.bisect_right(starts, addr) - 1
        return syms[k] if k >= 0 and syms[k][0] <= addr < syms[k][0] + max(syms[k][1], 1) else None

    def py_node(code):
        f, q = pyf.get(str(code), ""), pyq.get(str(code), "")
        f = os.path.realpath(f) if f else ""
        if not f.startswith(root + os.sep) or not f.endswith(".py"):
            return None
        mod = os.path.relpath(f, base)[:-3].replace(os.sep, ".")
        if q == "<module>":
            return "py:" + mod
        q = re.sub(r"(\.)?<[^>]*>$", "", re.sub(r"\.<locals>", "", q))
        return "py:" + mod + ("." + q if q else "")

    edges = collections.Counter()
    for k, n in m.get("@entry", {}).items():
        ip, ret, code, parent = map(int, k.split(","))
        callee = c_node(by_start.get(ip - bias))
        if not callee:
            continue
        inside = None if stripped else containing(ret - 1 - bias)  # ret - 1: the call instruction itself
        if inside:
            caller, via = c_node(inside), "native"
        elif parent:
            caller, via = c_node(by_start.get(parent - bias)), "native, through the C API"  # C -> interpreter -> C
        else:
            caller, via = py_node(code), "native boundary"  # the interpreter called it: its current Python frame
        if caller and caller != callee:
            edges[(caller, callee, via)] += n
    for k, n in m.get("@c2py", {}).items():
        ip, code = map(int, k.split(","))
        caller, callee = c_node(by_start.get(ip - bias)), py_node(code)
        if caller and callee:
            edges[(caller, callee, "native boundary")] += n
    json.dump({"observed_by": "eBPF (boundary.bt)", "edges": [{"from": f, "to": t, "kind": "calls", "via": v, "count": c}
                                                             for (f, t, v), c in sorted(edges.items())]}, open(a.out, "w"), indent=1)


if __name__ == "__main__":
    main()
