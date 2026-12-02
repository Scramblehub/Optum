#!/usr/bin/env python3
"""The observer's JavaScript call counts (optum-observe --calls, node --jitless) and V8's code log into an Optum trace, by the rules of the
profiler-based JS tracer it replaced (js_profile_trace.py, retired in December 2026), so `optum verify`
reads both the same way:

- each function is named from V8's log (node --log-code: code-creation lines give its name,
  file:line:col and its SharedFunctionInfo's address; sfi-move lines follow it when the garbage
  collector moves it), and mapped to the graph's JS function whose lines enclose it, so anonymous
  callbacks count as their enclosing named function;
- only the project's files (under --root, outside node_modules); getters and setters left out; a
  constructor counts as its class (`new X()`) unless the graph has an explicit call to it
  (`super(...)`); a class's implicit constructor counts as the class, and the base constructor it
  calls is left out.

Unlike the tracer, nothing is sampled: every call is counted (no skip-level artifacts to set aside).

    python3 js_calls_to_trace.py calls.json --logs DIR --graph graph.json --root DIR -o trace.json

--logs: the directory of V8's logs, one per process (v8-<pid>.log, from --logfile=DIR/v8-%p.log
--no-logfile-per-isolate); each count is named from its own process's log.
"""
import argparse
import collections
import json
import os
import re
import sys

LOC = re.compile(r"^(.*?)\s*(\S+):(\d+):(\d+)$")  # "f /path/file.js:2:11" or " /path/file.js:1:1"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("calls")
    ap.add_argument("--logs", required=True)
    ap.add_argument("--graph", required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args()
    root = os.path.realpath(a.root)

    # Each process's SharedFunctionInfos: their names and places; moves (garbage collection) followed.
    functions, moves = collections.defaultdict(dict), 0
    for name in os.listdir(a.logs):
        m_ = re.match(r"v8-(\d+)\.log$", name)
        if not m_:
            continue
        pid, here = int(m_.group(1)), functions[int(m_.group(1))]
        for line in open(os.path.join(a.logs, name), errors="replace"):
            if line.startswith("code-creation,"):
                f = line.rstrip("\n").split(",")
                if len(f) >= 9:
                    try:
                        here[int(f[7], 16)] = f[6]
                    except ValueError:
                        pass
            elif line.startswith("sfi-move,"):
                f = line.rstrip("\n").split(",")
                src, dst = int(f[1], 16), int(f[2], 16)
                if src in here:
                    here[dst] = here[src]
                moves += 1

    g = json.load(open(a.graph))
    calls_in_graph = {(e["from"], e["to"]) for e in g["edges"] if e["kind"] == "calls"}
    accessors = {n["id"] for n in g["nodes"] if n.get("attrs", {}).get("accessor")}
    spans, classes = collections.defaultdict(list), {}
    for n in g["nodes"]:
        if n.get("frontend") == "js" and "loc" in n and n["kind"] == "data_type":
            classes[(n["loc"]["file"], n["loc"].get("line", 1), n.get("name"))] = n["id"]
        if n.get("frontend") == "js" and "loc" in n and n["kind"] in ("function", "module"):
            loc = n["loc"]
            spans[loc["file"]].append((loc.get("line", 1), loc.get("end_line", 10**9), n["id"]))

    def node(pid, addr):
        """(graph node id, whether the function starts there with a name) for a process's SharedFunctionInfo."""
        text = functions.get(pid, {}).get(addr - 1 if addr & 1 else addr)  # the log's addresses are untagged
        if not text:
            return None, False
        m = LOC.match(text.strip())
        if not m:
            return None, False
        name, path, line = m.group(1).strip(), m.group(2), int(m.group(3))
        if path.startswith("file://"):
            path = path[7:]
        path = os.path.realpath(path)
        if not path.startswith(root + os.sep) or "/node_modules/" in path[len(root):]:
            return None, False
        rel = os.path.relpath(path, root)
        implicit = classes.get((rel, line, name))
        if implicit:
            return implicit, True
        best, starts = None, False
        for s, e, i in spans.get(rel, []):
            if s <= line <= e and (best is None or s >= best[0]):
                best, starts = (s, i), s == line and name != ""
        return (best[1] if best else None), starts

    m = {}
    for line in open(a.calls):
        line = line.strip()
        if line:
            d = json.loads(line)
            if d.get("type") == "map":
                m.update(d["data"])
            elif d.get("kind") == "calls.js":  # optum-observe --calls
                key = f"{d['pid']},{d['caller']},{d['callee']}"
                m.setdefault("@calls", {})[key] = m.get("@calls", {}).get(key, 0) + d["count"]
    implicit_ids = set(classes.values())
    calls, stats = collections.Counter(), collections.Counter()
    for key, n in m.get("@calls", {}).items():
        pid, caller_a, callee_a = map(int, key.split(","))
        stats["calls"] += n
        if pid not in functions:
            stats["no_log_for_process"] += n
            continue
        callee, starts = node(pid, callee_a)
        caller, _ = node(pid, caller_a) if caller_a else (None, False)
        if not callee or not caller or not starts or callee in accessors:
            stats["not_the_projects"] += n
            continue
        if caller in implicit_ids and callee.endswith(".constructor"):
            continue  # an implicit constructor's super(...)
        if callee.endswith(".constructor") and (caller, callee) not in calls_in_graph:
            callee = callee[: -len(".constructor")]
        if callee != caller:
            calls[(caller, callee)] += n
            stats["kept"] += n
    stats["sfi_moves"] = moves
    json.dump({"trace_version": "0.1", "source": root, "language": "javascript",
               "observed_by": "eBPF (optum-observe --calls, node --jitless), every call counted", "stats": dict(stats),
               "calls": [{"from": x, "to": y, "count": c} for (x, y), c in sorted(calls.items())], "skip_level_artifacts": []},
              open(a.out, "w"), indent=1)
    print(json.dumps(dict(stats)), file=sys.stderr)


if __name__ == "__main__":
    main()
