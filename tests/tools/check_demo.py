#!/usr/bin/env python3
"""The saved demo (demo/) is what demo/make_demo.py and this optum make today: regenerated into a
temporary folder and compared file by file, so the demo never goes stale under the suite.

    check_demo.py OPTUM_BINARY        # on a difference: python3 demo/make_demo.py --optum OPTUM_BINARY"""
import filecmp
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
DEMO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "demo")
with tempfile.TemporaryDirectory() as d:
    subprocess.run([sys.executable, os.path.join(DEMO, "make_demo.py"), "--out", d, "--optum", OPTUM], check=True, capture_output=True)
    stale = []
    for root, _, files in os.walk(d):
        for f in files:
            rel = os.path.relpath(os.path.join(root, f), d)
            saved = os.path.join(DEMO, rel)
            if not os.path.exists(saved) or not filecmp.cmp(os.path.join(root, f), saved, shallow=False):
                stale.append(rel)
    if stale:
        sys.exit(f"the saved demo is stale ({', '.join(sorted(stale))}): python3 demo/make_demo.py --optum {OPTUM}")
print("demo current")
