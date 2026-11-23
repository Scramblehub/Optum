#!/usr/bin/env python3
"""Score what Optum learns from a SaaS round against its answer key (docs/plans/saas-plateau.md).

    python3 testco/saas/score.py stripe [RUN]     # the latest run if RUN is left out

Takes the run's slice of the tool's recordings (between the answer key's window), runs `optum infer`
on it, and scores, per kind, never only the total:

  operations       the company's operations: recall and precision against the answer key
  resources        each operation's resource: action endpoints (POST /invoices/{}/pay) belong to
                   their parent record (invoices), not to a resource named after the verb
  lifecycles       the statuses each record type goes through, as the tool reports them
  writes explained the tool's own writes (from its event feed): explained by Optum (linked to a
                   cause), or named as unseen; the rest are silently missed
  usage share      operations used against what the tool's published description offers

Writes score.json and score.md beside the answer key, and appends the round to rounds.jsonl, so the
plateau shows as a trend.
"""
import datetime
import json
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TESTCO = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(TESTCO, "stages"))
from stage1 import optum_binary  # noqa: E402

CONTRACT_FOR = {"stripe": "payments"}  # the tool's published description, in testco/data/contracts/
LIFECYCLE_RESOURCE = {"payment_intent": "payment_intents", "invoice": "invoices", "subscription": "subscriptions"}


def parent_resource(template):
    """What an operation acts on: /v1/invoices/{}/pay -> invoices; /v1/customers/{} -> customers."""
    parts = [p for p in template.split(" ", 1)[1].split("/") if p and p != "v1"]
    named = [p for p in parts if p != "{}"]
    if len(parts) >= 3 and parts[-2] == "{}":  # /resource/{id}/verb: an action on the record
        return named[-2]
    return named[-1] if named else ""


def score(tool, run_dir):
    key = json.load(open(os.path.join(run_dir, "answer_key.json")))
    t0, t1 = key["window"]
    with tempfile.TemporaryDirectory() as work:
        rec = os.path.join(work, "rec")
        os.makedirs(rec)
        lo = datetime.datetime.fromisoformat(t0) - datetime.timedelta(seconds=5)
        hi = datetime.datetime.fromisoformat(t1) + datetime.timedelta(seconds=5)
        n = 0
        with open(os.path.join(rec, f"{tool}.jsonl"), "w") as out:
            for line in open(os.path.join(TESTCO, "recordings", f"{tool}.jsonl")):
                at = datetime.datetime.fromisoformat(json.loads(line)["started"].replace("Z", "+00:00"))
                if lo <= at <= hi:
                    out.write(line)
                    n += 1
        r = subprocess.run([optum_binary(), "infer", rec, "-o", os.path.join(work, "specs"), "-q"], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit(f"optum infer: {r.stderr.strip()[-400:]}")
        spec = json.load(open(os.path.join(work, "specs", f"{tool}.spec.json")))

    learned = spec["operations"]
    expected = set(key["operations"])
    found = set(learned)
    ops = {"expected": len(expected), "learned": len(found), "recall": round(len(expected & found) / len(expected), 3) if expected else None,
           "precision": round(len(expected & found) / len(found), 3) if found else None,
           "missed": sorted(expected - found), "extra": sorted(found - expected)}

    res_ok, res_wrong = 0, []
    for op in sorted(expected & found):
        want, got = parent_resource(op), learned[op].get("resource")
        if want == got:
            res_ok += 1
        else:
            res_wrong.append(f"{op}: learnt as '{got}', acts on '{want}'")
    resources = {"correct": res_ok, "of": len(expected & found), "wrong": res_wrong}

    want_status = {}
    for obj in key["lifecycles"].values():
        want_status.setdefault(LIFECYCLE_RESOURCE.get(obj["kind"], obj["kind"]), set()).add(obj["status"])
    for inv in key["subscription"]["renewal_invoices"]:
        want_status.setdefault("invoices", set()).add(inv["status"])
    got_status = {}
    for res, ts in (spec.get("status_changes") or {}).items():
        for t in ts if isinstance(ts, list) else []:
            for k in ("from", "to"):
                if isinstance(t, dict) and t.get(k):
                    got_status.setdefault(res, set()).add(t[k])
    for op, o in learned.items():
        for s in o.get("status_sent", []):
            got_status.setdefault(o.get("resource"), set()).add(s)
    lc = {res: {"expected": sorted(v), "learned": sorted(got_status.get(res, set())), "found": len(v & got_status.get(res, set()))}
          for res, v in sorted(want_status.items())}
    lifecycles = {"statuses_expected": sum(len(v) for v in want_status.values()), "statuses_found": sum(x["found"] for x in lc.values()),
                  "by_resource": lc}

    by_vendor = key["vendor_logic"]["writes_by_stripe_itself"] if tool == "stripe" else key["vendor_logic"]["writes_by_tool_itself"]
    writes = {"by_the_tool_itself": by_vendor, "explained": 0, "named_as_unseen": 0, "silently_missed": by_vendor,
              "why": "optum infer learns from the company's traffic only: the tool's event feed and audit log aren't read yet, and "
                     "nothing in the output says writes happened that no call explains"}

    usage = None
    contract = os.path.join(TESTCO, "data", "contracts", f"{CONTRACT_FOR.get(tool, tool)}.json")
    if os.path.exists(contract):
        offered = {o["method"] + " " + o["path"] for o in json.load(open(contract))["operations"]}
        used = {op for op in found if op in offered}
        usage = {"operations_used": len(found), "matched_to_description": len(used), "offered": len(offered),
                 "share": round(100.0 * len(used) / len(offered), 1) if offered else None,
                 "unmatched": sorted(found - used)}
    return {"score_version": "0.1", "tool": tool, "run": key["run"], "recorded_lines": n,
            "operations": ops, "resources": resources, "lifecycles": lifecycles, "writes_explained": writes, "usage": usage}


def markdown(s):
    o, rs, lc, w, u = s["operations"], s["resources"], s["lifecycles"], s["writes_explained"], s["usage"]
    md = [f"# {s['tool']}: round score, run {s['run']}", "",
          "| Kind | Score |", "|---|---|",
          f"| operations | recall {o['recall']}, precision {o['precision']} ({o['learned']} learnt, {o['expected']} expected) |",
          f"| resources | {rs['correct']} of {rs['of']} right |",
          f"| lifecycles | {lc['statuses_found']} of {lc['statuses_expected']} statuses |",
          f"| writes explained | {w['explained']} of {w['by_the_tool_itself']} explained, {w['named_as_unseen']} named as unseen, "
          f"{w['silently_missed']} silently missed |"]
    if u:
        md.append(f"| usage share | {u['matched_to_description']} of {u['offered']} offered operations ({u['share']}%) |")
    md += ["", "## What's wrong", ""]
    md += [f"- resource: {x}" for x in rs["wrong"]]
    md += [f"- lifecycle, {res}: expected {v['expected']}, learnt {v['learned']}" for res, v in lc["by_resource"].items() if v["found"] < len(v["expected"])]
    md += [f"- operation missed: {x}" for x in o["missed"]] + [f"- operation extra: {x}" for x in o["extra"]]
    md += [f"- writes: {w['why']}"]
    if u and u["unmatched"]:
        md += [f"- usage: not matched to the published description: {', '.join(u['unmatched'])}"]
    return "\n".join(md) + "\n"


def main():
    tool = sys.argv[1] if len(sys.argv) > 1 else "stripe"
    base = os.path.join(TESTCO, "data", "saas", tool)
    run = sys.argv[2] if len(sys.argv) > 2 else sorted(d for d in os.listdir(base) if os.path.exists(os.path.join(base, d, "answer_key.json")))[-1]
    s = score(tool, os.path.join(base, run))
    json.dump(s, open(os.path.join(base, run, "score.json"), "w"), indent=1)
    open(os.path.join(base, run, "score.md"), "w").write(markdown(s))
    with open(os.path.join(base, "rounds.jsonl"), "a") as f:
        f.write(json.dumps({"at": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"), "run": run,
                            "optum": subprocess.run(["git", "-C", TESTCO, "rev-parse", "--short", "HEAD"], capture_output=True, text=True).stdout.strip(),
                            "operations_recall": s["operations"]["recall"], "resources": [s["resources"]["correct"], s["resources"]["of"]],
                            "statuses": [s["lifecycles"]["statuses_found"], s["lifecycles"]["statuses_expected"]],
                            "writes_explained_or_named": s["writes_explained"]["explained"] + s["writes_explained"]["named_as_unseen"],
                            "writes_by_tool": s["writes_explained"]["by_the_tool_itself"]}) + "\n")
    print(markdown(s))


if __name__ == "__main__":
    main()
