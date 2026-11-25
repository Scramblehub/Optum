#!/usr/bin/env python3
"""native_calls.bt's counts (bpftrace -f json) into an Optum trace: which function of a native binary
called which, named from the binary's own symbols and debug information (nm -S -l), with nothing
specific to the language it was written in.

Each count is (the function's address, the return address on top of the stack at its entry). Each
process maps the binary at its own address: the offset is the one that makes the probed address a
function's start (page-aligned, the same for every call in a process; the commonest such offset
wins). The caller is the function whose range holds the return address; one outside the binary
(a test program calling the library, a C library calling back) is counted apart, not guessed.

Node ids as Optum's C frontend names them: c:<file relative to the root>#<function> (--prefix for
other languages). Names are demangled (C++, Rust).

    python3 native_calls_to_trace.py calls.json --binary libfoo.so.1 [--binary bar ...] --root SRC -o trace.json

Each count names the binary it was probed in (its place in the --binary list, as native_probe.sh
numbered them). A caller in another binary than its callee (a test program calling the library) is
counted apart, as outside the binary.
"""
import argparse
import bisect
import collections
import json
import os
import re
import subprocess
import sys


# Compiler-made copies and aliases of a function carry its name plus a suffix (GCC: .localalias,
# .part.N, .isra.N, .constprop.N, .cold; LLVM: .llvm.N): they are that function in the source.
CLONE = re.compile(r"\.(localalias|part|isra|constprop|cold|lto_priv|llvm)(\.\d+)*.*$")


def symbols(binary):
    """(start, size, name, file) for each function with a size, sorted by start."""
    out = subprocess.run(["nm", "-S", "-l", "-C", "--defined-only", binary], capture_output=True, text=True, check=True).stdout
    syms = []
    for line in out.splitlines():
        head, _, where = line.partition("\t")
        parts = head.split(maxsplit=3)  # demangled names (C++, Rust) can hold spaces
        if len(parts) != 4 or parts[2] not in ("T", "t", "W", "w"):
            continue
        start, size, _, name = int(parts[0], 16), int(parts[1], 16), parts[2], parts[3]
        file = where.rsplit(":", 1)[0] if where else ""
        syms.append((start, size, CLONE.sub("", name), file))
    return sorted(syms)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("calls")
    ap.add_argument("--binary", required=True, action="append")
    ap.add_argument("--root", required=True)
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--prefix", default="c", help="the node id prefix: Optum's frontend for the language (c, cpp, go, rust)")
    a = ap.parse_args()
    root = os.path.realpath(a.root)
    tables = []
    for b in a.binary:
        syms = symbols(b)
        tables.append((syms, [s[0] for s in syms], {s[0]: s for s in syms}))
    counts = {}
    for line in open(a.calls):
        line = line.strip()
        if line:
            d = json.loads(line)
            if d.get("type") == "map":
                counts.update(d["data"].get("@calls", {}))

    def candidates(b, ip):
        return [ip - s for s in tables[b][1] if ip - s >= 0 and (ip - s) % 4096 == 0]  # 0: a non-PIE executable (Go)

    # Each process's load offset: the one most calls agree on.
    votes = collections.Counter()
    for key, n in counts.items():
        b, ip, _ = key.split(",")
        for off in candidates(int(b), int(ip)):
            votes[(int(b), off)] += n

    def name_of(sym):
        start, size, name, file = sym
        f = os.path.realpath(file) if file else ""
        rel = os.path.relpath(f, root) if f.startswith(root + os.sep) else None
        return f"{a.prefix}:{rel}#{name}" if rel else None

    def containing(b, addr):
        syms, starts, _ = tables[b]
        k = bisect.bisect_right(starts, addr) - 1
        if k >= 0 and syms[k][0] <= addr < syms[k][0] + max(syms[k][1], 1):
            return syms[k]
        return None

    calls = collections.Counter()
    stats = collections.Counter()
    for key, n in counts.items():
        b, ip, ret = key.split(",")
        b, ip, ret = int(b), int(ip), int(ret)
        cands = sorted(candidates(b, ip), key=lambda off: -votes[(b, off)])
        stats["calls"] += n
        if not cands:
            stats["no_load_offset"] += n
            continue
        bias = cands[0]
        callee = tables[b][2].get(ip - bias)
        # ret - 1: the call instruction's own last byte. A call to a function that never returns
        # (an error that longjmps, abort) can be its caller's last instruction, so the return
        # address itself is the next function's first byte (unwinders look up ret - 1 for this).
        caller = containing(b, ret - 1 - bias)
        if caller is None:
            stats["caller_outside_binary"] += n
            continue
        # A wrapper the compiler generated (Go's interface and pointer-receiver wrappers, file
        # "<autogenerated>", or no source file at all) is no function of the source: passed through,
        # below, as is code in the binary without debug information calling back into the source.
        f = name_of(caller) or (("gen", caller[2]) if not caller[3] or caller[3].startswith("<") else None)
        t = name_of(callee) or (("gen", callee[2]) if not callee[3] or callee[3].startswith("<") else None)
        if not f or not t:
            stats["outside_root"] += n
            continue
        calls[(f, t)] += n
    # caller -> wrapper -> target is caller -> target (the wrapper's calls shared by its callers' counts).
    gen_in, gen_out = collections.defaultdict(list), collections.defaultdict(list)
    for (f, t), n in list(calls.items()):
        if isinstance(t, tuple):
            gen_in[t].append((f, n))
        if isinstance(f, tuple):
            gen_out[f].append((t, n))
    for w, ins in gen_in.items():
        total = sum(n for _, n in ins)
        for f, n_in in ins:
            for t, n_out in gen_out.get(w, []):
                if not isinstance(f, tuple) and not isinstance(t, tuple):
                    calls[(f, t)] += max(1, round(n_out * n_in / total))
                    stats["through_generated_wrappers"] += n_in
    for k in [k for k in calls if isinstance(k[0], tuple) or isinstance(k[1], tuple)]:
        del calls[k]
    stats["kept"] = sum(calls.values())
    json.dump({"trace_version": "0.1", "source": root, "language": "c", "observed_by": "eBPF (native_calls.bt), no tracer, no instrumentation",
               "stats": dict(stats), "calls": [{"from": f, "to": t, "count": n} for (f, t), n in sorted(calls.items())]},
              open(a.out, "w"), indent=1)
    print(json.dumps(dict(stats)), file=sys.stderr)


if __name__ == "__main__":
    main()
