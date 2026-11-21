#!/usr/bin/env python3
"""optum cost on fixed inputs (tests/fixtures/cost): every line carries its basis; the totals add up;
the staff time the old way costs is counted on the SaaS side; the decision follows the margin and
flips where the report says; break-even is the one-time cost over the monthly saving; a made-up bill
makes the case "illustrative".

    check_cost.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
FIX = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "fixtures", "cost")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731


def case(inputs):
    with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False) as f:
        json.dump(inputs, f)
    out = subprocess.run([OPTUM, "cost", "--measurements", os.path.join(FIX, "measurements.json"), "--inputs", f.name, "-f", "json"],
                         capture_output=True, text=True, check=True)
    os.unlink(f.name)
    return json.loads(out.stdout)


inputs = json.load(open(os.path.join(FIX, "inputs.json")))
r = case(inputs)
check(all(l["basis"] for l in r["lines"]), "every line has its basis")
own = round(sum(l["monthly"] for l in r["lines"] if l["side"] == "owning"), 2)
saas = round(sum(l["monthly"] for l in r["lines"] if l["side"] == "SaaS today"), 2)
check(abs(own - r["monthly"]["owning"]) < 0.02 and abs(saas - r["monthly"]["saas"]) < 0.02, f"the totals add up: {own} {saas} vs {r['monthly']}")
check(any("by hand" in l["item"] and l["monthly"] == 40.0 for l in r["lines"]), "the old way's staff time counted on the SaaS side (1 h × 40)")
check(r["decision"] == "replace" and abs(r["break_even_months"] - r["one_time"]["cost"] / r["monthly"]["saving"]) < 0.02, f"replace, break-even: {r}")
check("illustrative" in r["firmness"], "a made-up bill makes the case illustrative")
# Where it flips: upkeep just above the stated threshold makes it keep.
threshold = float(r["flips_if"][0].split("above ")[1].split(" ")[0])
inputs["people"]["upkeep_hours_per_month"] = threshold + 0.05
check(case(inputs)["decision"] == "keep", f"upkeep above {threshold} h flips it to keep")
inputs["people"]["upkeep_hours_per_month"] = max(0.0, threshold - 0.05)
check(case(inputs)["decision"] == "replace", "just below it, replace")
# Without the staff-time line, the cheap SaaS wins: the people cost of owning outweighs it.
inputs["saas"] = [s for s in inputs["saas"] if "hours_per_month" not in s]
inputs["people"]["upkeep_hours_per_month"] = 0.5
check(case(inputs)["decision"] == "keep", "without the old way's staff time, keep")
if fails:
    sys.exit("FAIL:\n  " + "\n  ".join(fails))
print("optum cost: lines with their basis, totals that add up, the decision and where it flips")
