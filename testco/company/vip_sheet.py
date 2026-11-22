#!/usr/bin/env python3
"""Weekly: the VIP list into the shared spreadsheet, where staff keep their notes on each VIP.

Written by the customer-care lead, who used to paste vip_report.py's output in by hand. Updates each
VIP's name and order count by email and adds new VIPs; never touches the notes column, which staff
write.
"""
import requests

from common import SHEETS, tool_tokens
from vip_report import vips


def sync():
    t = tool_tokens()["sheets"]
    auth = {"Authorization": "Bearer " + t["key"]}
    table = f"{SHEETS}/docs/{t['doc']}/tables/VIPs/records"
    rows = []
    for email, name, _address, n in vips():
        first, _, last = name.partition(" ")
        rows.append({"require": {"email": email}, "fields": {"first_name": first, "last_name": last, "orders": n}})
    for i in range(0, len(rows), 100):
        requests.put(table, json={"records": rows[i:i + 100]}, headers=auth, timeout=60).raise_for_status()
    print(f"vip sheet: {len(rows)} VIPs written")


if __name__ == "__main__":
    sync()
