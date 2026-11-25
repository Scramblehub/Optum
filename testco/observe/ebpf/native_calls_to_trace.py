#!/usr/bin/env python3
"""native_calls.bt's counts (bpftrace -f json) into an Optum trace: which function of a native binary
called which, named from the binary's own symbols and debug information (nm -S -l), with nothing
specific to the language it was written in.

Each count is (the function's address, the return address on top of the stack at its entry). Each
process maps the binary at its own address: the offset is the one that makes the probed address a
function's start (page-aligned, the same for every call in a process; the commonest such offset
wins). The caller is the function whose range holds the return address; one outside the binary
(a test program calling the library, a C library calling back) is counted apart, not guessed.

Node ids as Optum's C frontend names them: c:<file relative to the root>#<function>.

    python3 native_calls_to_trace.py calls.json --binary libfoo.so.1 --root SRC -o trace.json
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
    out = subprocess.run(["nm", "-S", "-l", "--defined-only", binary], capture_output=True, text=True, check=True).stdout
    syms = []
    for line in out.splitlines():
        head, _, where = line.partition("\t")
        parts = head.split()
        if len(parts) != 4 or parts[2] not in ("T", "t", "W", "w"):
            continue
        start, size, _, name = int(parts[0], 16), int(parts[1], 16), parts[2], parts[3]
        file = where.rsplit(":", 1)[0] if where else ""
        syms.append((start, size, CLONE.sub("", name), file))
    return sorted(syms)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("calls")
    ap.add_argument("--binary", required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args()
    root = os.path.realpath(a.root)
    syms = symbols(a.binary)
    starts = [s[0] for s in syms]
    by_start = {s[0]: s for s in syms}
    counts = {}
    for line in open(a.calls):
        line = line.strip()
        if line:
            d = json.loads(line)
            if d.get("type") == "map":
                counts.update(d["data"].get("@calls", {}))

    def candidates(ip):
        return [ip - s for s in starts if ip - s > 0 and (ip - s) % 4096 == 0]

    # Each process's load offset: the one most calls agree on.
    votes = collections.Counter()
    for key, n in counts.items():
        _, ip, _ = key.split(",")
        for b in candidates(int(ip)):
            votes[b] += n
    biases = {b for b, v in votes.items() if v > 0}

    def name_of(sym):
        start, size, name, file = sym
        f = os.path.realpath(file) if file else ""
        rel = os.path.relpath(f, root) if f.startswith(root + os.sep) else None
        return f"c:{rel}#{name}" if rel else None

    def containing(addr):
        k = bisect.bisect_right(starts, addr) - 1
        if k >= 0 and syms[k][0] <= addr < syms[k][0] + max(syms[k][1], 1):
            return syms[k]
        return None

    calls = collections.Counter()
    stats = collections.Counter()
    for key, n in counts.items():
        _, ip, ret = key.split(",")
        ip, ret = int(ip), int(ret)
        cands = sorted(candidates(ip), key=lambda b: -votes[b])
        stats["calls"] += n
        if not cands:
            stats["no_load_offset"] += n
            continue
        bias = cands[0]
        callee = by_start.get(ip - bias)
        caller = containing(ret - bias)
        if caller is None:
            stats["caller_outside_binary"] += n
            continue
        f, t = name_of(caller), name_of(callee)
        if not f or not t:
            stats["outside_root"] += n
            continue
        calls[(f, t)] += n
        stats["kept"] += n
    json.dump({"trace_version": "0.1", "source": root, "language": "c", "observed_by": "eBPF (native_calls.bt), no tracer, no instrumentation",
               "stats": dict(stats), "calls": [{"from": f, "to": t, "count": n} for (f, t), n in sorted(calls.items())]},
              open(a.out, "w"), indent=1)
    print(json.dumps(dict(stats)), file=sys.stderr)


if __name__ == "__main__":
    main()
