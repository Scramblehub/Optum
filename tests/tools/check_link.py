#!/usr/bin/env python3
"""optum link on the test company's data (testco/README.md, "The data"), generated fresh into a
temporary folder, scored against its ground truth: link precision at least 99% (docs/plans/phase3.md,
"Data moves by identity"), the two John Smiths never linked, Catherine Novak's two emails joined
only through her phone (and left apart, as a miss and not a false link, when no source has the
phone), every link with its evidence, and --redact leaving no email address in the output.

    check_link.py OPTUM_BINARY PYTHON"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM, PY = sys.argv[1], sys.argv[2]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
TOOLS = ["shop", "crm", "sheets", "forms", "helpdesk", "marketing", "scheduling", "payments", "accounting"]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731


def link(data, tools, *extra):
    files = [os.path.join(data, t + ".json") for t in tools]
    out = subprocess.run([OPTUM, "link", *files, "--truth", os.path.join(data, "ground_truth.json"), "-f", "json", *extra],
                         capture_output=True, text=True, check=True)
    return out.stdout, json.loads(out.stdout)


with tempfile.TemporaryDirectory() as data:
    subprocess.run([PY, os.path.join(ROOT, "testco", "generate.py"), "-o", data], check=True, capture_output=True)
    _, r = link(data, TOOLS)
    s = r["score"]
    check(s["precision"] is not None and s["precision"] >= 0.99, f"precision {s['precision']} below 0.99")
    check(not s["false_links"], f"false links: {s['false_links'][:3]}")
    check(s["truth_pairs"] > 1000, f"only {s['truth_pairs']} true pairs scored")
    check(s["traps"]["two_people_one_name"]["ever_linked"] is False, "the two John Smiths were linked")
    check(s["traps"]["one_person_two_emails"]["groups"] == 1, "Catherine Novak's records: one cluster when the CRM's phone joins them")
    for c in r["clusters"]:
        check(len(c["records"]) == len({x["tool"] for x in c["records"]}), f"{c['cluster']}: two records of one tool")
        for l in c["links"]:
            check(l["key"] in ("email", "phone", "id") and l["value"] and l["a"]["field"] and l["b"]["field"],
                  f"{c['cluster']}: a link without its evidence: {l}")
    check(r["counts"]["linked_records"] + r["counts"]["unlinked_records"] + r["counts"]["held_in_conflicts"] == r["counts"]["records"],
          "every record is linked, unlinked or held")
    check(r["by_tool"]["payments"]["linked"] == 302, "payments: only its customers link; a charge's receipt_email is a reference")
    print(f"testco link: precision {s['precision']}, recall {s['recall']} over {s['truth_pairs']} true pairs")

    # Without the CRM nothing connects cathy.novak@ to catherine.novak6@ (the shop has the phone,
    # but no other tool left does): two groups, a recall miss, never a false link.
    _, r2 = link(data, [t for t in TOOLS if t != "crm"])
    s2 = r2["score"]
    check(s2["traps"]["one_person_two_emails"]["groups"] == 2, "without the CRM's phone, Catherine Novak's two emails stay apart")
    check(s2["precision"] == 1.0, f"without the CRM, precision {s2['precision']}")
    check(s2["miss_reasons"].get("no shared identity key", 0) >= 1, "the split counted as a miss, with its reason")

    text, r3 = link(data, TOOLS, "--redact")
    check("@" not in text, "--redact: an email address in the output")
    check(r3["score"]["precision"] == s["precision"], "--redact changes nothing but the shown values")

if fails:
    sys.exit("FAIL:\n  " + "\n  ".join(fails))
print("optum link: precision >= 99% on the test company, traps right, evidence on every link, --redact hides keys")
