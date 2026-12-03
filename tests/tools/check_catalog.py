#!/usr/bin/env python3
"""The vendor catalog (Core/catalog/vendors.json) holds together: every vendor has a name, a category the
catalog defines and at least one domain; no domain belongs to two vendors (a visit would be counted twice);
every app host sits under its vendor's own domains, as a host name, not a path; "apps" is a list of names;
every category has a path (build, keep, consolidate); a build category says what to build (records, what it
must do, when it's accepted), and a keep category how to connect to it.

    check_catalog.py"""
import json
import os
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
c = json.load(open(os.path.join(ROOT, "Core", "catalog", "vendors.json")))
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731

cats = c.get("categories", {})
owner = {}
names = set()
for v in c.get("vendors", []):
    n = v.get("vendor", "")
    check(n and n not in names, f"a vendor with no name, or twice: {n!r}")
    names.add(n)
    check(v.get("category") in cats, f"{n}: category {v.get('category')!r} isn't defined")
    ds = v.get("domains", [])
    check(bool(ds), f"{n}: no domain")
    for d in ds:
        check(d == d.lower() and "/" not in d and " " not in d, f"{n}: {d!r} isn't a host name")
        check(d not in owner, f"{d}: both {owner.get(d)} and {n}")
        owner[d] = n
    for h in v.get("app_hosts", []):
        check("/" not in h and any(h == d or h.endswith("." + d) for d in ds), f"{n}: app host {h!r} isn't under its domains")
    if "apps" in v:
        check(isinstance(v["apps"], list) and all(isinstance(a, str) and a for a in v["apps"]), f"{n}: apps isn't a list of names")
for k, cat in cats.items():
    check(cat.get("path") in ("build", "keep", "consolidate"), f"category {k}: path {cat.get('path')!r}")
    check(bool(cat.get("why")), f"category {k}: no why")
    if cat.get("path") == "build":
        check(all(cat.get(x) for x in ("records", "must_do", "accept")), f"category {k}: a build without records, must_do and accept")
    if cat.get("path") == "keep":
        check(bool(cat.get("integrate")), f"category {k}: a keep without how to connect to it")
check(len(names) >= 200, f"about 200 vendors: {len(names)}")

print("catalog: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
