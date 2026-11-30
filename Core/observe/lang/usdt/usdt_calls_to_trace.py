#!/usr/bin/env python3
"""usdt_calls.bt's counts (bpftrace -f json) into an Optum trace, for Ruby or Java: which method called
which, kept where both are the program's own (under --root), named from what the runtime's probes
report.

  Ruby  a method is the program's when the file it is defined in is under the root;
        node ids rb:<file relative to the root>#<Class>#<method>
  Java  a method is the program's when its class was compiled under the root (<root>/<pkg>/<Class>.class);
        node ids java:<pkg.Class>.<method>

The caller of the first method seen on a thread is <top>: the script itself (Ruby) or a frame that
started before the observer attached (Java's launcher, a thread pool): kept as py-style "<top>".

    python3 usdt_calls_to_trace.py calls.json --runtime ruby|java --root DIR -o trace.json
"""
import argparse
import json
import os


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("calls")
    ap.add_argument("--runtime", choices=["ruby", "java"], required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args()
    root = os.path.realpath(a.root)
    m = {}
    for line in open(a.calls):
        line = line.strip()
        if line:
            d = json.loads(line)
            if d.get("type") == "map":
                m.update(d["data"])
    meth, cls, files = m.get("@meth", {}), m.get("@cls", {}), m.get("@file", {})

    def node(c, mm):
        """The node id of (class, method) as keyed, or None when it isn't the program's."""
        if mm == "0":
            return "<top>"
        if a.runtime == "ruby":
            f = files.get(f"{c},{mm}", "")
            f = os.path.realpath(f) if f else ""
            if not f.startswith(root + os.sep):
                return None
            return f"rb:{os.path.relpath(f, root)}#{c}#{meth.get(mm, '?')}"
        name = cls.get(c, "")  # java/lang/Object
        if not os.path.exists(os.path.join(root, name + ".class")):
            return None
        return f"java:{name.replace('/', '.')}.{meth.get(mm, '?')}"

    calls, stats = {}, {"calls": 0, "kept": 0, "outside_root": 0}
    for key, n in m.get("@calls", {}).items():
        c1, m1, c2, m2 = key.rsplit(",", 3) if a.runtime == "java" else _split_ruby(key)
        stats["calls"] += n
        f, t = node(c1, m1), node(c2, m2)
        if not f or not t:
            stats["outside_root"] += n
            continue
        calls[(f, t)] = calls.get((f, t), 0) + n
        stats["kept"] += n
    json.dump({"trace_version": "0.1", "source": root, "language": a.runtime, "observed_by": "eBPF (usdt_calls.bt): the runtime's own probes",
               "stats": stats, "calls": [{"from": f, "to": t, "count": n} for (f, t), n in sorted(calls.items())]}, open(a.out, "w"), indent=1)


def _split_ruby(key):
    """Ruby keys: caller class (text), caller method (address), callee class (text), callee method.
    A class name holds no comma; the method fields are numbers."""
    parts = key.split(",")
    return parts[0], parts[1], parts[2], parts[3]


if __name__ == "__main__":
    main()
