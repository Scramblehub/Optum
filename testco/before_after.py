#!/usr/bin/env python3
"""Before and after each stage, in the core's own figures (optum model's simplicity block,
docs/simplicity.md): services paid for, places a customer is kept, lines of glue, integrations.

    python3 testco/before_after.py [-o testco/data/before_after]   # writes <name>.md and .json per comparison

Each period is a slice of the recordings, the deployment as it was declared then (a system retired
later is still paid for), and the company's code as it was (glue retired by a stage left out):

  start      the recordings' first record          to stage 1's shadow step   (n8n and the old webhook)
  between    stage 1 retired                       to stage 2's shadow step
  now        stage 2 retired                       to the last record

Compared: stage 1 (start -> between), stage 2 (between -> now), and both (start -> now). The step
times come from data/stage1/state.json and data/stage2/state.json (local time; turned into UTC here,
as the recordings are). Nothing here is the analysis: the figures and the comparison are
`optum model` and `optum model --compare`, which also warn when two windows aren't comparable.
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
sys.path.insert(0, os.path.join(TESTCO, "stages"))
from stage1 import optum_binary  # noqa: E402

# What each stage retired: systems (in the deployment) and the company's glue (files under company/).
RETIRED = {
    "stage1": {"systems": ["automation", "hooks"], "code": ["n8n", "payments_webhook.js", "nightly_sync.py"]},
    "stage2": {"systems": ["sheets", "forms"], "code": ["leads_sync.py", "vip_sheet.py"]},
}


def utc(local_iso):
    return datetime.datetime.fromisoformat(local_iso).astimezone(datetime.timezone.utc)


def step_time(stage, step, last=False):
    steps = [s for s in json.load(open(os.path.join(TESTCO, "data", stage, "state.json")))["steps"] if s["step"] == step]
    return utc((steps[-1] if last else steps[0])["at"])


def slice_recordings(src, dst, t0, t1):
    os.makedirs(dst)
    n = 0
    for f in os.listdir(src):
        if not f.endswith(".jsonl"):
            continue
        with open(os.path.join(src, f)) as fin, open(os.path.join(dst, f), "w") as fout:
            for line in fin:
                try:
                    at = datetime.datetime.fromisoformat(json.loads(line)["started"].replace("Z", "+00:00"))
                except (ValueError, KeyError):
                    continue
                if t0 <= at < t1:
                    fout.write(line)
                    n += 1
    return n


def period(work, name, t0, t1, retired_stages):
    """The recordings, deployment and code of one period, and its model."""
    folder = os.path.join(work, name)
    n = slice_recordings(os.path.join(TESTCO, "recordings"), os.path.join(folder, "recordings"), t0, t1)
    dep = json.load(open(os.path.join(TESTCO, "deployment.json")))
    gone = {s for st in retired_stages for s in RETIRED[st]["systems"]}
    for sname, sys_ in dep["systems"].items():
        if sname not in gone:
            sys_.pop("retired", None)  # retired later: still paid for in this period
    json.dump(dep, open(os.path.join(folder, "deployment.json"), "w"), indent=1)
    code = os.path.join(folder, "company")
    gone_code = {c for st in retired_stages for c in RETIRED[st]["code"]}
    shutil.copytree(os.path.join(TESTCO, "company"), code, ignore=shutil.ignore_patterns("__pycache__", *gone_code))
    out = os.path.join(folder, "model.json")
    args = [optum_binary(), "model", code, "--adapter", f"python3 {ROOT}/Core/adapters/n8n/optum_n8n.py",
            "--recordings", os.path.join(folder, "recordings"), "--deployment", os.path.join(folder, "deployment.json"),
            "-f", "json", "-o", out]
    if os.path.isdir(os.path.join(code, "n8n")):
        args += ["--n8n", os.path.join(code, "n8n")]
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"optum model ({name}): {r.stderr.strip()[-600:]}")
    print(f"{name:8} {t0:%Y-%m-%d %H:%M} to {t1:%Y-%m-%d %H:%M} UTC: {n} records")
    return out


# ------------------------------------------------------------- places a customer is kept: holdings

def harness_get(url, auth=None):
    import base64
    import urllib.request
    h = {"X-Optum-Harness": "testco"}
    if auth:
        h["Authorization"] = "Basic " + base64.b64encode(f"{auth[0]}:{auth[1]}".encode()).decode()
    with urllib.request.urlopen(urllib.request.Request(url, headers=h), timeout=300) as r:
        return json.loads(r.read())


def people(tool, records):
    """One record per person a tool holds, as far as its own emails say (a tool that keeps someone
    twice, on two tabs or as two responses, keeps them in one place); records without an email stay."""
    seen, out = set(), []
    for r in records:
        e = (r.get("email") or "").strip().lower()
        if e and e in seen:
            continue
        seen.add(e)
        out.append(r)
    return {"tool": tool, "records": out}


def live_holdings():
    sys.path.insert(0, TESTCO)
    from load import Odoo
    shop, page = [], 1
    while True:
        batch = harness_get(f"http://127.0.0.1:8080/wp-json/wc/v3/customers?per_page=100&page={page}",
                            ("admin", "testcoShopApiPassword00"))
        if not batch:
            break
        shop += [{"id": c["id"], "email": c["email"], "billing": {"phone": (c.get("billing") or {}).get("phone")}} for c in batch]
        page += 1
    crm, offset = [], 0
    while True:
        page = harness_get(f"http://127.0.0.1:8090/api/v1/Contact?select=emailAddress,phoneNumber&maxSize=200&offset={offset}",
                           ("admin", "testcoCrmApiPassword00"))
        crm += [{"id": c["id"], "email": c.get("emailAddress"), "phone": c.get("phoneNumber")} for c in page["list"]]
        offset += 200
        if offset >= page["total"]:
            break
    acc = [{"id": p["id"], "email": p["email"] or None}
           for p in Odoo()("res.partner", "search_read", [["email", "!=", False]], fields=["email"])]
    return [people("shop", shop), people("crm", crm), people("accounting", acc)]


def holdings_report(out_dir):
    """Stage 2's effect on where people are kept: the same live shop, CRM and accounting on both sides;
    before, the spreadsheet and form responses as archived when stage 2 retired them; after, the owned
    lists service. Linked by `optum link` (identity only); its "places" are the figure."""
    archive = os.path.join(TESTCO, "data", "stage2", "archive")
    retired = step_time("stage2", "retire", last=True)
    sheets = json.load(open(os.path.join(archive, "sheets.json")))
    sheet_people = [{"id": f"vips-{r['id']}", "email": r["fields"].get("email")} for r in sheets["VIPs"]] + \
                   [{"id": f"leads-{r['id']}", "email": r["fields"].get("email")} for r in sheets["Leads"]]
    forms = [{"id": r["Id"], "email": r.get("email")} for r in json.load(open(os.path.join(archive, "form-responses.json")))]
    owned = [{"id": f"vip-{v['email']}", "email": v["email"]} for v in harness_get("http://127.0.0.1:7200/lists/vips")] + \
            [{"id": f"resp-{r['submission_id']}", "email": r["email"]} for r in harness_get("http://127.0.0.1:7200/forms/responses")
             if datetime.datetime.fromisoformat(r["received_at"]) < retired]  # as of the archive: the same moment
    live = live_holdings()
    sides = {"before": live + [people("sheets", sheet_people), people("forms", forms)],
             "after": live + [people("owned-lists", owned)]}
    result = {}
    with tempfile.TemporaryDirectory() as work:
        for side, sources in sides.items():
            paths = []
            for src in sources:
                path = os.path.join(work, f"{side}-{src['tool']}.json")
                json.dump(src, open(path, "w"))
                paths.append(path)
            r = subprocess.run([optum_binary(), "link", *paths, "--phone-country", "44"], capture_output=True, text=True)
            if r.returncode:
                sys.exit(f"optum link: {r.stderr.strip()}")
            rep = json.loads(r.stdout)
            open(os.path.join(out_dir, f"link-{side}.json"), "w").write(r.stdout)  # for optum proposal
            result[side] = {"tools": [s["tool"] for s in sources], "places": rep["places"],
                            "records": {t: v["records"] for t, v in rep["by_tool"].items()}}
    json.dump(result, open(os.path.join(out_dir, "places.json"), "w"), indent=1)
    b, a = result["before"]["places"], result["after"]["places"]
    md = ["# Places a customer is kept: stage 2", "",
          "Every system's people, linked by identity (`optum link`: email, phone with country code; never names). "
          "Shop, CRM and accounting are the same live data on both sides; before adds the spreadsheet and the form "
          "responses (archived when stage 2 retired them), after adds the owned lists service.", "",
          "| Figure | Before | After |", "|---|---|---|",
          f"| systems holding people | {len(result['before']['tools'])} | {len(result['after']['tools'])} |",
          f"| people | {b['people']} | {a['people']} |",
          f"| places per person (median) | {b['median']} | {a['median']} |",
          f"| places per person (max) | {b['max']} | {a['max']} |",
          f"| people kept in more than one place | {b['in_more_than_one']} | {a['in_more_than_one']} |",
          f"| by number of places | {b['by_systems']} | {a['by_systems']} |", "", b["rule"] + "."]
    open(os.path.join(out_dir, "places.md"), "w").write("\n".join(md) + "\n")
    print(f"places: {os.path.join(out_dir, 'places.md')}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-o", "--out", default=os.path.join(TESTCO, "data", "before_after"))
    a = ap.parse_args()
    first = min(datetime.datetime.fromisoformat(json.loads(open(os.path.join(TESTCO, "recordings", f)).readline())["started"]
                                                .replace("Z", "+00:00"))
                for f in os.listdir(os.path.join(TESTCO, "recordings")) if f.endswith(".jsonl"))
    end = datetime.datetime.now(datetime.timezone.utc)
    s1_shadow, s1_retire = step_time("stage1", "shadow"), step_time("stage1", "retire", last=True)
    s2_shadow, s2_retire = step_time("stage2", "shadow"), step_time("stage2", "retire", last=True)
    os.makedirs(a.out, exist_ok=True)
    with tempfile.TemporaryDirectory() as work:
        models = {"start": period(work, "start", first, s1_shadow, []),
                  "between": period(work, "between", s1_retire, s2_shadow, ["stage1"]),
                  "now": period(work, "now", s2_retire, end, ["stage1", "stage2"])}
        for name, (b, f) in {"stage1": ("start", "between"), "stage2": ("between", "now"), "both": ("start", "now")}.items():
            for fmt in ("md", "json"):
                r = subprocess.run([optum_binary(), "model", "--compare", models[b], models[f], "-f", fmt, "--force"],
                                   capture_output=True, text=True)
                open(os.path.join(a.out, f"{name}.{fmt}"), "w").write(r.stdout + (r.stderr if fmt == "md" else ""))
            print(f"{name}: {os.path.join(a.out, name + '.md')}")
        for name, path in models.items():
            shutil.copy(path, os.path.join(a.out, f"model-{name}.json"))
    holdings_report(a.out)


if __name__ == "__main__":
    main()
