#!/usr/bin/env python3
"""A JavaScript repository's observed calls (tools/lab/plateau_js.sh) against the profiler tracer's
(Core/tracers/js_profile_trace.py on the plateau's recorded profiles), both mapped to the same graph;
where they disagree, the graph of the source says which is a real call.

    python3 tools/lab/compare_js.py OBS.json GRAPH.json PROFILES_DIR --root ROOT_THE_PROFILES_RECORDED
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

ap = argparse.ArgumentParser()
ap.add_argument("obs")
ap.add_argument("graph")
ap.add_argument("profiles")
ap.add_argument("--root", required=True)
a = ap.parse_args()
here = os.path.dirname(os.path.abspath(__file__))
with tempfile.TemporaryDirectory() as d:
    tr = os.path.join(d, "trace.json")
    subprocess.run([sys.executable, os.path.join(here, "..", "..", "Core", "tracers", "js_profile_trace.py"), "--graph", a.graph,
                    "--root", a.root, "--profiles", a.profiles, "-o", tr], check=True, capture_output=True)
    t = {(c["from"], c["to"]) for c in json.load(open(tr))["calls"]}
o = {(c["from"], c["to"]) for c in json.load(open(a.obs))["calls"]}
g = {(e["from"], e["to"]) for e in json.load(open(a.graph))["edges"] if e["kind"] == "calls"}
to, oo = t - o, o - t
short = lambda e: " -> ".join(x.split(":", 1)[1] for x in e)  # noqa: E731
print(f"profiler {len(t)}, observer {len(o)}, both {len(t & o)} ({100 * len(t & o) / max(len(t), 1):.1f}% of the profiler's)")
print(f"  profiler-only {len(to)}, in the source graph {sum(e in g for e in to)}: {[short(e) for e in sorted(to)][:6]}")
print(f"  observer-only {len(oo)}, in the source graph {sum(e in g for e in oo)}")
print(f"  observed edges the graph has (Optum's recall): {len(o & g)}/{len(o)} ({100 * len(o & g) / max(len(o), 1):.1f}%)"
      f"; the profiler's: {len(t & g)}/{len(t)} ({100 * len(t & g) / max(len(t), 1):.1f}%)")
