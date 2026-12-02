#!/usr/bin/env python3
"""The observer's Python call counts (optum-observe --calls; or py_calls.bt's, bpftrace -f json) into an Optum trace, by the rules of the per-language
tracer it is meant to replace (Core/tracers/python_trace.py), so `optum verify` and the plateau
comparisons read both the same way:

- only calls whose caller and callee are both under the root, named as the tracer names them;
- the caller must be at a call instruction (CALL..., read from the instruction offset the kernel
  recorded, in the bytecode compiled from the same source by the same Python);
- class bodies aren't calls; `<...>` code (genexpr, lambda) counts as its enclosing function;
- `Cls()` is a call to the class (the type of self), unless the line is `super().__init__(...)` or
  an explicit `X.__init__(...)`; a metaclass's `__new__` stays itself.

One rule differs from the tracer, on purpose: a generator (or coroutine) function's call is counted
where it is made (its frame starts, to make the generator), and its resumptions are not calls. The
tracer counts resumptions made at a call instruction (list(gen), next(g)) and misses the call itself
(`for x in gen()`), or gives it to whoever consumes the generator.

    python3 py_calls_to_trace.py calls.json --root DIR -o trace.json

Run it with the same Python as the observed program (the bytecode offsets are that version's).
"""
import argparse
import ast
import bisect
import dis
import inspect
import json
import linecache
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
CO_OPTIMIZED = inspect.CO_OPTIMIZED


def package_base(root):
    base = os.path.realpath(root)
    while os.path.exists(os.path.join(base, "__init__.py")) and os.path.dirname(base) != base:
        base = os.path.dirname(base)
    return base


def load_maps(path):
    """The counts and names, from optum-observe --calls (its calls.* lines), or from py_calls.bt
    (bpftrace -f json: its maps), in the bpftrace maps' shape."""
    maps = {}
    for line in open(path):
        line = line.strip()
        if not line:
            continue
        d = json.loads(line)
        if d.get("type") == "map":
            maps.update(d["data"])
        k = d.get("kind")
        if k == "calls.py":
            key = f"{d['pcode']},{d['pline']},{d['offset']},{d['code']},{d['line']},{d['tp']},{d['start']}"
            maps.setdefault("@calls", {})[key] = maps.get("@calls", {}).get(key, 0) + d["count"]
        elif k == "calls.py_code":
            key = f"{d['code']},{d['line']}"
            maps.setdefault("@file", {})[key] = d["file"]
            maps.setdefault("@qual", {})[key] = d["qual"]
            maps.setdefault("@flags", {})[key] = d["flags"]
        elif k == "calls.py_type":
            maps.setdefault("@tpname", {})[str(d["tp"])] = d["name"]
        elif k == "calls.stats":
            maps["full"] = d.get("not_counted_map_full", 0) > 0
    return maps


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("calls")
    ap.add_argument("--root", required=True)
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args()
    root = os.path.realpath(a.root)
    base = package_base(root)
    m = load_maps(a.calls)
    files, quals, flags, tpname = m.get("@file", {}), m.get("@qual", {}), m.get("@flags", {}), m.get("@tpname", {})

    def under(f):
        if not f or f.startswith("<"):
            return None
        f = os.path.realpath(f)
        return f if f.startswith(root + os.sep) or f == root else None

    def module_of(f):
        mod = os.path.relpath(f, base)[:-3].replace(os.sep, ".")
        return mod[: -len(".__init__")] if mod.endswith(".__init__") else mod

    def node_id(f, q):
        mod = module_of(f)
        if q == "<module>":
            return "py:" + mod
        q = re.sub(r"\.<locals>", "", q)
        sub = os.path.join(base, *(mod + "." + q.split(".")[0]).split("."))
        if "." not in q and (os.path.exists(sub + ".py") or os.path.exists(os.path.join(sub, "__init__.py"))):
            q += "@def"
        q = re.sub(r"(\.)?<[^>]*>$", "", q)
        return "py:" + mod + ("." + q if q else "")

    # The bytecode the program ran: compiled from the same source, found by qualified name and first line.
    codes = {}

    def code_of(f, q, line):
        key = (f, q, line)
        if key in codes:
            return codes[key]
        found = None
        try:
            top = compile(open(f, encoding="utf-8").read(), f, "exec")
        except (OSError, SyntaxError, ValueError):
            codes[key] = None
            return None
        todo = [top]
        while todo:
            c = todo.pop()
            if c.co_qualname == q and c.co_firstlineno == line:
                found = c
                break
            todo.extend(x for x in c.co_consts if hasattr(x, "co_code"))
        codes[key] = found
        return found

    instr = {}

    def at_call(code, offset):
        """The instruction at a byte offset (its last one at or before), and its line."""
        if code not in instr:
            ins = list(dis.get_instructions(code))
            instr[code] = ([i.offset for i in ins], ins)
        offs, ins = instr[code]
        k = bisect.bisect_right(offs, offset) - 1
        if k < 0:
            return False, None
        return ins[k].opname.startswith("CALL") and not ins[k].opname.startswith("CALL_INTRINSIC"), ins[k].positions.lineno

    # The classes under the root, by name: a constructor's self type named by tp_name -> its node id.
    classes, class_bases, classes_by_qual = {}, {}, {}
    for dirpath, _, names in os.walk(root):
        for n in names:
            if n.endswith(".py"):
                p = os.path.join(dirpath, n)
                try:
                    tree = ast.parse(open(p, encoding="utf-8").read())
                except (OSError, SyntaxError, ValueError):
                    continue

                def walk(node, prefix):
                    # Every class, however deep (inside a loop or an if in a function, too).
                    for ch in ast.iter_child_nodes(node):
                        if not isinstance(ch, (ast.ClassDef, ast.FunctionDef, ast.AsyncFunctionDef)):
                            walk(ch, prefix)
                            continue
                        if isinstance(ch, ast.ClassDef):
                            classes.setdefault(ch.name, set()).add(node_id(p, prefix + ch.name))
                            classes_by_qual.setdefault(prefix + ch.name, set()).add(node_id(p, prefix + ch.name))
                            class_bases.setdefault(ch.name, set()).update(
                                b.id if isinstance(b, ast.Name) else b.attr for b in ch.bases if isinstance(b, (ast.Name, ast.Attribute)))
                            walk(ch, prefix + ch.name + ".")
                        elif isinstance(ch, (ast.FunctionDef, ast.AsyncFunctionDef)):
                            walk(ch, prefix + ch.name + ".<locals>.")

                walk(tree, "")

    full = m.get("full") or len(m.get("@calls", {})) >= int(os.environ.get("BPFTRACE_MAX_MAP_KEYS", "0") or 0) > 0
    metaclasses = {"type", "ABCMeta"}
    changed = True
    while changed:
        changed = False
        for cname, bases in class_bases.items():
            if cname not in metaclasses and bases & metaclasses:
                metaclasses.add(cname)
                changed = True
    calls, stats = {}, {"map_full": full, "generator_resumed": 0, "hits": 0, "under_root": 0, "not_a_call_site": 0, "no_bytecode": 0, "class_body": 0, "names_missing": 0}
    for key, n in m.get("@calls", {}).items():
        pcode, pline, offset, code, line, tp, start = key.split(",")
        stats["hits"] += n
        pf, pq = files.get(f"{pcode},{pline}"), quals.get(f"{pcode},{pline}")
        cf, cq = files.get(f"{code},{line}"), quals.get(f"{code},{line}")
        if None in (pf, pq, cf, cq):
            stats["names_missing"] += n
            continue
        pf, cf = under(pf), under(cf)
        if not pf or not cf:
            continue
        stats["under_root"] += n
        if cq.split(".")[-1].startswith("<"):
            continue  # the tracer skips <...> code as a callee
        cflags = flags.get(f"{code},{line}", 0)
        if not cflags & CO_OPTIMIZED:
            stats["class_body"] += n
            continue
        if cflags & (inspect.CO_GENERATOR | inspect.CO_COROUTINE | inspect.CO_ASYNC_GENERATOR) and start != "1":
            stats["generator_resumed"] += n  # not a call: its call made it (counted when it started)
            continue
        pcode_obj = code_of(pf, pq, int(pline))
        if pcode_obj is None:
            stats["no_bytecode"] += n
            continue
        ok, call_line = at_call(pcode_obj, int(offset))
        if not ok:
            stats["not_a_call_site"] += n
            continue
        caller, callee = node_id(pf, pq), node_id(cf, cq)
        name = cq.split(".")[-1]
        if name in ("__init__", "__new__"):
            src = linecache.getline(pf, call_line or 0)
            if "super(" not in src and "." + name + "(" not in src:
                tq = tpname.get(tp, "")  # the class's qualified name (or its name, for a built-in type)
                t = tq.split(".")[-1]
                cands = classes_by_qual.get(tq) or classes.get(t, set())
                if name == "__new__" and t in metaclasses:
                    pass  # a metaclass building a class: kept as its __new__, as the tracer does
                elif cands:
                    # The class by its name; where several share it (a vendored copy, a local class
                    # per function), the one defined in the calling function, then in the module that
                    # defines the constructor, then in the caller's module.
                    mod_of = lambda i: i.rsplit(".", 1)[0]
                    ctor_mod = "py:" + module_of(cf)
                    ranked = sorted(cands, key=lambda c: (not c.startswith(caller + "."), mod_of(c) != ctor_mod and not c.startswith(ctor_mod + "."),
                                                          not c.startswith("py:" + module_of(pf) + "."), c))
                    callee = ranked[0]
                elif name == "__init__":
                    callee = callee[: -len(".__init__")]
        if callee == caller:
            continue
        rec = calls.setdefault((caller, callee), [0, set(), 0])
        rec[0] += n
        if call_line and len(rec[1]) < 20:
            rec[1].add(call_line)

    json.dump({"trace_version": "0.1", "source": root, "language": "python", "observed_by": "eBPF (optum-observe --calls), no tracer in the process",
               "stats": stats,
               "calls": [dict({"from": x, "to": y, "count": c, "lines": sorted(ls)}, **({"from_c": fc} if fc else {}))
                         for (x, y), (c, ls, fc) in sorted(calls.items())]}, open(a.out, "w"), indent=1)
    print(json.dumps(stats), file=sys.stderr)


if __name__ == "__main__":
    main()
