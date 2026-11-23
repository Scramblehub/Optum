#!/usr/bin/env python3
"""The optum-observe command for a run on the test company: each container's cgroup resolved, the
converter attached. Prints the command for the person with root to start.

    python3 testco/observe/ebpf/observe_cmd.py [CONTAINER...] [--comm NAME]... [--out DIR]
    # default: owned-lists generated-lifecycle, comm optumscenario, out testco/data/ebpf/run
It only prints the command: run what it prints (as root) to start observing.
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
args = sys.argv[1:]
out = "testco/data/ebpf/run"
if "--out" in args:
    i = args.index("--out")
    out = args[i + 1]
    del args[i:i + 2]
comms = [args[i + 1] for i, a in enumerate(args) if a == "--comm"] or ["optumscenario"]
containers = [a for i, a in enumerate(args) if a != "--comm" and (i == 0 or args[i - 1] != "--comm")] or ["owned-lists", "generated-lifecycle"]
scope = []
for c in containers:
    r = subprocess.run(["docker", "inspect", "-f", "{{.Id}}", f"testco-{c}-1"], capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"{c}: docker inspect failed: {r.stderr.strip()[:200]}\n(no access to Docker? run this with sudo, or from a shell in the docker group)")
    cid = r.stdout.strip()
    path = f"/sys/fs/cgroup/system.slice/docker-{cid}.scope"
    if not cid or not os.path.isdir(path):
        sys.exit(f"{c}: no cgroup at {path}")
    scope += ["--cgroup", f"{c}={path}"]
for n in comms:
    scope += ["--comm", n]
print("# Run this (it observes until Ctrl-C):", file=sys.stderr)
print(f"cd {ROOT} && sudo build/release/Core/observe/optum-observe {' '.join(scope)} \\\n"
      f"  | python3 testco/observe/ebpf/to_recordings.py {out} --deployment testco/deployment.json --tool api.stripe.com=stripe")
