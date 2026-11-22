#!/usr/bin/env python3
"""The loop back after stage 2: learn the company as it runs now, the services the stages built
included, and find the next round of waste (`optum next`, docs/loop-back.md).

    python3 testco/loop_back.py [-o testco/data/loop_back]   # model-<round>.json, next-<round>.md/.json

The code is the company's own (the glue the
stages retired left out) plus every service the stages built that still runs, copied in under its own
name: they import the company's `common` module, as they do in their containers. The deployment
gains, for each built service, the client that runs it ("runs", so its traffic is its own) and the
stage that built it ("built"); they leave "actors", which is for what Optum doesn't analyse.

Two rounds, so the second says what's new: before stage 2 (stage 1's retire step to stage 2's shadow
step, with stage 1's services and the leads plan) and after it (stage 2's retire step to the last
record, with every built service), each finding new since the round before, still there, or gone.
Nothing here is the analysis: the models are `optum model`, the rounds are `optum next`.
"""
import argparse
import datetime
import json
import os
import shutil
import subprocess
import sys
import tempfile

TESTCO = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TESTCO)
sys.path.insert(0, TESTCO)
from before_after import RETIRED, slice_recordings, step_time  # noqa: E402
sys.path.insert(0, os.path.join(TESTCO, "stages"))
from stage1 import optum_binary  # noqa: E402

# The services the stages built that run in compose.yaml: client (container) -> source, module,
# the stage that built it, and who built it.
BUILT = {
    "owned": ("owned/orders_service.py", "owned_orders", "stage1", "stage 1 (by hand)"),
    "generated-orders": ("generated/orders/service.py", "generated_orders", "stage1", "stage 1 (optum generate)"),
    "generated-webhook": ("generated/webhook/service.py", "generated_webhook", "stage1", "stage 1 (optum generate)"),
    "generated-lifecycle": ("generated/lifecycle/service.py", "generated_lifecycle", "stage1", "stage 1 (optum generate)"),
    "owned-lists": ("owned/lists_service.py", "owned_lists", "stage2", "stage 2 (by hand, from the learned specs)"),
}


def run(args, what):
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"{what}: {r.stderr.strip()[-600:]}")
    return r


def learn(work, name, t0, t1, stages, out_dir, plans=(), previous=None, label=""):
    """One round: the window's recordings, the code as it ran then (the built services of `stages`
    included, their glue left out), the model, and optum next. Returns the round's JSON path."""
    folder = os.path.join(work, name)
    n = slice_recordings(os.path.join(TESTCO, "recordings"), os.path.join(folder, "recordings"), t0, t1)
    code = os.path.join(folder, "company")
    gone = {c for st in stages for c in RETIRED[st]["code"]}
    shutil.copytree(os.path.join(TESTCO, "company"), code, ignore=shutil.ignore_patterns("__pycache__", *gone))
    dep = json.load(open(os.path.join(TESTCO, "deployment.json")))
    retired = {s for st in stages for s in RETIRED[st]["systems"]}
    for sname, sys_ in dep["systems"].items():
        if sname not in retired:
            sys_.pop("retired", None)  # retired later: still paid for in this window
    dep.setdefault("built", {})
    for client, (src, module, stage, by) in BUILT.items():
        if stage not in stages:
            continue
        shutil.copy(os.path.join(TESTCO, src), os.path.join(code, module + ".py"))
        dep["runs"][client] = [f"py:{module}"]
        dep["built"][f"py:{module}"] = by
        dep["actors"].pop(client, None)
    json.dump(dep, open(os.path.join(folder, "deployment.json"), "w"), indent=1)
    model = os.path.join(out_dir, f"model-{name}.json")
    args = [optum_binary(), "model", code, "--recordings", os.path.join(folder, "recordings"),
            "--deployment", os.path.join(folder, "deployment.json"),
            "--contracts", os.path.join(TESTCO, "data", "contracts"), "-f", "json", "-o", model]
    if os.path.isdir(os.path.join(code, "n8n")):
        args += ["--adapter", f"python3 {ROOT}/Core/adapters/n8n/optum_n8n.py", "--n8n", os.path.join(code, "n8n")]
    run(args, f"optum model ({name})")
    print(f"{name:7} {t0:%Y-%m-%d %H:%M} to {t1:%Y-%m-%d %H:%M} UTC: {n} records")
    for fmt, ext in (("markdown", "md"), ("json", "json")):
        args = [optum_binary(), "next", "--label", label, "--model", model, "-f", fmt, "-o", os.path.join(out_dir, f"next-{name}.{ext}")]
        for p in plans:
            args += ["--plan", p]
        if previous:
            args += ["--previous", previous]
        run(args, f"optum next ({name})")
    return os.path.join(out_dir, f"next-{name}.json")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-o", "--out", default=os.path.join(TESTCO, "data", "loop_back"))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    s1_retire = step_time("stage1", "retire", last=True)
    s2_shadow, s2_retire = step_time("stage2", "shadow"), step_time("stage2", "retire", last=True)
    end = datetime.datetime.now(datetime.timezone.utc)
    with tempfile.TemporaryDirectory() as work:
        before = learn(work, "before", s1_retire, s2_shadow, ["stage1"], a.out,
                       plans=[os.path.join(TESTCO, "generated", "leads.plan.json")], label="before stage 2")
        after = learn(work, "after", s2_retire, end, ["stage1", "stage2"], a.out, previous=before, label="after stage 2")
    r = json.load(open(after))
    print(f"after stage 2: {r['summary']['findings']} findings {r['summary']['by_round']}, {len(r['gone'])} gone: "
          f"{os.path.join(a.out, 'next-after.md')}")


if __name__ == "__main__":
    main()
