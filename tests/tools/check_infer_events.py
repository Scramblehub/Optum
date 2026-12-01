#!/usr/bin/env python3
"""optum infer --events (docs/plans/saas-plateau.md): a tool's event feed, each event attributed to a
recorded call, Optum's own harness call, a call made around the recorder, or the tool itself; the
statuses events carry count toward the lifecycle; without a feed, the spec says the tool's own
writes weren't observed.

    check_infer_events.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda c, w: c or fails.append(w)  # noqa: E731


def rec(t, method, path, resp, req_id, harness=False):
    r = {"recording_version": "0.1", "tool": "stripe", "started": t, "duration_ms": 5, "method": method, "path": path, "query": {},
         "request": {"headers": {}, "body": {}}, "response": {"status": 200, "headers": {"request-id": req_id}, "body": resp}, "client": "app"}
    if harness:
        r["harness"] = "testco"
    return r


with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, "rec"))
    with open(os.path.join(d, "rec", "stripe.jsonl"), "w") as f:
        for r in (rec("2026-11-20T10:00:00Z", "POST", "/v1/subscriptions", {"id": "sub_1", "status": "active"}, "req_company"),
                  rec("2026-11-20T10:01:00Z", "POST", "/v1/test_helpers/test_clocks/clock_1/advance", {"id": "clock_1"}, "req_setup", True)):
            f.write(json.dumps(r) + "\n")
    events = [{"tool": "stripe", "type": "customer.subscription.created", "resource": "subscriptions", "record": "sub_1", "status": "active", "request": "req_company"},
              {"tool": "stripe", "type": "test_helpers.test_clock.advancing", "resource": "test_clocks", "record": "clock_1", "status": None, "request": "req_setup"},
              {"tool": "stripe", "type": "customer.updated", "resource": "customers", "record": "cus_1", "status": None, "request": "req_dashboard"},
              {"tool": "stripe", "type": "customer.subscription.updated", "resource": "subscriptions", "record": "sub_1", "status": "past_due", "request": None}]
    with open(os.path.join(d, "events.jsonl"), "w") as f:
        f.writelines(json.dumps(e) + "\n" for e in events)
    r = subprocess.run([OPTUM, "infer", os.path.join(d, "rec"), "-o", os.path.join(d, "specs"), "-q", "--events", os.path.join(d, "events.jsonl")],
                       capture_output=True, text=True)
    check(r.returncode == 0, f"optum infer failed: {r.stderr[-300:]}")
    own = json.load(open(os.path.join(d, "specs", "stripe.spec.json")))["own_writes"]
    bt = own["by_type"]
    check(bt["customer.subscription.created"]["by_a_recorded_call"] == 1, f"the company's call: {bt}")
    check(bt["test_helpers.test_clock.advancing"]["by_optums_harness"] == 1, "Optum's own setup call")
    check(bt["customer.updated"]["by_a_call_not_recorded"] == 1, "a call around the recorder (a person in the dashboard)")
    check(bt["customer.subscription.updated"]["by_the_tool_itself"] == 1 and own["by_the_tool_itself"] == 1, "the tool by itself")
    check(own["statuses_seen_in_events"]["subscriptions"] == {"active": 1, "past_due": 1}, f"statuses from events: {own['statuses_seen_in_events']}")
    r = subprocess.run([OPTUM, "infer", os.path.join(d, "rec"), "-o", os.path.join(d, "specs2"), "-q"], capture_output=True, text=True)
    own = json.load(open(os.path.join(d, "specs2", "stripe.spec.json")))["own_writes"]
    check(own["observed"] is False and "never show" in own["note"], "without a feed, the blind spot is named")

# A recording cut short mid-write (the recorder stopped): the line is skipped and said, never fatal.
with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, "rec"))
    good = rec("2026-11-20T10:00:00Z", "POST", "/v1/subscriptions", {"id": "sub_1", "status": "active"}, "req_1")
    with open(os.path.join(d, "rec", "stripe.jsonl"), "w") as f:
        f.write(json.dumps(good) + "\n" + json.dumps(good)[:40] + "\n")
    r = subprocess.run([OPTUM, "infer", os.path.join(d, "rec"), "-o", os.path.join(d, "s"), "-q"], capture_output=True, text=True)
    check(r.returncode == 0 and "1 unreadable line skipped" in r.stderr and "line 2" in r.stderr, f"a cut-short line skipped: {r.returncode} {r.stderr}")

if fails:
    print("FAIL:\n  " + "\n  ".join(fails))
    sys.exit(1)
print("infer --events: four causes told apart, statuses from events, the blind spot named without a feed; a cut-short line skipped")
