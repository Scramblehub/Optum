#!/usr/bin/env python3
"""Stripe's event feed, normalised for `optum infer --events` (an adapter: docs/plans/saas-plateau.md).

    python3 testco/saas/stripe_events.py RUN_DIR        # writes RUN_DIR/events.jsonl for the run's window

Stripe keeps every event for 30 days (GET /v1/events). Each becomes one line:
  {"tool": "stripe", "at", "type", "resource" (the API path name: invoice -> invoices), "record",
   "status" (the record's status in the event, if it has one), "request" (the request that caused it,
   or null when Stripe did it by itself)}
Read with the harness header: fetching the feed is Optum's, not the company's traffic.
"""
import datetime
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from stripe_scenario import Stripe, secret  # noqa: E402

# Stripe's object names to the names its API paths use, where adding an "s" isn't it.
PATH_NAME = {"test_helpers.test_clock": "test_clocks"}


def main():
    run_dir = sys.argv[1]
    key = json.load(open(os.path.join(run_dir, "answer_key.json")))
    t0 = int(datetime.datetime.fromisoformat(key["window"][0]).timestamp()) - 5
    t1 = int(datetime.datetime.fromisoformat(key["window"][1]).timestamp()) + 5
    st = Stripe(secret("STRIPE_SECRET_KEY"), key["run"])
    out, after, n = open(os.path.join(run_dir, "events.jsonl"), "w"), None, 0
    while True:
        params = {"limit": 100, "created": {"gte": t0, "lte": t1}}
        if after:
            params["starting_after"] = after
        page = st.call("GET", "/events", params, "", harness=True)[1]
        for e in page["data"]:
            obj = e["data"]["object"]
            kind = obj.get("object", "")
            out.write(json.dumps({"tool": "stripe", "at": datetime.datetime.fromtimestamp(e["created"], datetime.timezone.utc).isoformat(),
                                  "type": e["type"], "resource": PATH_NAME.get(kind, kind + "s"), "record": obj.get("id"),
                                  "status": obj.get("status") if isinstance(obj.get("status"), str) else None,
                                  "request": (e.get("request") or {}).get("id")}) + "\n")
            n += 1
        if not page.get("has_more"):
            break
        after = page["data"][-1]["id"]
    print(f"{n} events -> {os.path.join(run_dir, 'events.jsonl')}")


if __name__ == "__main__":
    main()
