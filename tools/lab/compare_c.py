#!/usr/bin/env python3
"""A C repository's observed calls (tools/lab/plateau_c.sh, run in the lab VM) against the plateau's
two references: the compiler's call graph (gcc -O0 -fcallgraph-info, the round 1 ground truth: its
.ci files) and Optum's C graph (optum graph on the same source).

    python3 tools/lab/compare_c.py OBS.json --ci DIR --graph GRAPH.json [--json]

  observed            edges seen running the tests, whose caller is in a file gcc's graph compiled
                      (the others: outside_compiler_scope)
  in_compiler         ...that gcc's call graph has
  indirect            ...that it doesn't, from a function that makes calls through pointers (gcc
                      draws those to a placeholder, with no target: run time names it)
  other               ...neither (to read one by one)
  compiler_coverage   of gcc's edges between functions the tests ran, how many were seen
  optum               of the observed edges, how many Optum's C graph has (the plateau's metric for
                      Python and JavaScript, now measurable for C)
"""
import argparse
import glob
import json
import os
import re

ap = argparse.ArgumentParser()
ap.add_argument("obs")
ap.add_argument("--ci", required=True)
ap.add_argument("--graph", required=True)
ap.add_argument("--json", action="store_true")
a = ap.parse_args()

name = lambda node: node.split("#", 1)[1]  # noqa: E731
obs = {(c["from"], c["to"]) for c in json.load(open(a.obs))["calls"]}
by_name = {(name(x), name(y)) for x, y in obs}
gcc, indirect, defined = set(), set(), set()
for f in glob.glob(os.path.join(a.ci, "*.ci")):
    text = open(f, errors="replace").read()
    # Functions defined in a compiled file: the nodes gcc draws as boxes (declarations only, defined
    # elsewhere or nowhere compiled, are drawn as ellipses). A static one's title carries its file.
    defined.update(m.group(1).split(":")[-1] for m in re.finditer(r'node: \{ title: "([^"]+)"[^}\n]*\}', text)
                   if "ellipse" not in m.group(0))
    for m in re.finditer(r'edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"', text):
        src, dst = m.group(1).split(":")[-1], m.group(2).split(":")[-1]
        (indirect.add(src) if dst == "__indirect_call" else gcc.add((src, dst)))
# Judged only where gcc's graph covers the caller (the files round 1 compiled); the rest are listed apart.
outside = {(x, y) for x, y in by_name if x not in defined}
by_name = by_name - outside
ran = {x for x, _ in by_name} | {y for _, y in by_name}
gcc_ran = {(x, y) for x, y in gcc if x in ran and y in ran}
not_gcc = by_name - gcc
graph = json.load(open(a.graph))
calls = {(e["from"], e["to"]) for e in graph["edges"] if e["kind"] == "calls"}
out = {"observed": len(by_name), "outside_compiler_scope": len(outside), "in_compiler": len(by_name & gcc),
       "indirect": sum(1 for x, _ in not_gcc if x in indirect), "other": sorted(f"{x} -> {y}" for x, y in not_gcc if x not in indirect),
       "compiler_coverage": [len(gcc_ran & by_name), len(gcc_ran)],
       "optum": [len(obs & calls), len(obs)], "optum_missed": sorted(f"{name(x)} -> {name(y)}" for x, y in obs - calls)}
if a.json:
    print(json.dumps(out, indent=1))
else:
    cc, oc = out["compiler_coverage"], out["optum"]
    print(f"observed {out['observed']} (+{out['outside_compiler_scope']} in files gcc's graph didn't compile): in gcc's graph {out['in_compiler']}, indirect {out['indirect']}, other {len(out['other'])}"
          f" | gcc edges between functions run, seen: {cc[0]}/{cc[1]} ({100 * cc[0] / max(cc[1], 1):.1f}%)"
          f" | Optum's graph has {oc[0]}/{oc[1]} ({100 * oc[0] / max(oc[1], 1):.1f}%)")
    if out["other"]:
        print("  other:", out["other"][:8])
