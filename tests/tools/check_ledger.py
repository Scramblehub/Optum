#!/usr/bin/env python3
"""optum ledger: savings from real invoices (docs/plans/end-goal-gaps.md, gap 3). An accounting export
(CSV, and JSON lines) with a CRM billed monthly and retired in April yet billed again in May, a forms
tool on an annual invoice (spread over its days) retired in March, a shop that stays, and a vendor no
system names. Each retired tool's baseline is its average bill before it went, naming its invoices;
each month shows what was saved, Optum's costs (with a risk margin) and the net; the CRM's May bill
and the unknown vendor are findings; the subscription is priced from complexity and size, and capped
below the old bill when the rule would price above it. Two currencies are refused, and so is a mix of
invoices with and without a currency. Malformed invoices are skipped with their reason, never misread:
a day that doesn't exist, a date with junk after it, an amount with text after it or not a number, a
period that ends before it starts; "£1,234.50" is 1234.50; a vendor with two systems needs a "system"
column, or the invoice is skipped rather than given to the last system listed.

    check_ledger.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
near = lambda a, b: abs(a - b) < 0.011  # noqa: E731

with tempfile.TemporaryDirectory() as d:
    csv = os.path.join(d, "bills.csv")
    with open(csv, "w") as f:
        f.write("Supplier,Invoice Number,Date,Period_Start,Period_End,Total,Currency\n")
        for m in ("01", "02", "03", "04", "05"):
            f.write(f"HubCRM,CRM-{m},2026-{m}-01,2026-{m}-01,2026-{m}-{'28' if m == '02' else '30' if m in ('04',) else '31'},120.00,GBP\n")
        f.write('FormCo,"FC-2025",2025-03-01,2025-03-01,2026-02-28,1200.00,GBP\n')
        for m in ("01", "02", "03", "04", "05"):
            f.write(f"ShopCo,SH-{m},2026-{m}-03,,,50.00,GBP\n")
    jl = os.path.join(d, "card.jsonl")
    with open(jl, "w") as f:
        f.write(json.dumps({"merchant": "MysteryAI", "id": "card-77", "date": "2026-05-12", "amount": 30, "currency": "GBP"}) + "\n")
    dep = os.path.join(d, "dep.json")
    json.dump({"systems": {"crm": {"vendor": "HubCRM", "retired": "2026-04-10"}, "forms": {"vendor": "FormCo", "retired": "2026-03-01"},
                           "shop": {"vendor": "ShopCo"}}}, open(dep, "w"))
    costs = os.path.join(d, "costs.json")
    json.dump({"currency": "GBP", "lines": [{"item": "hosting", "monthly": 10, "basis": "measured"},
                                             {"item": "maintenance", "hours_per_month": 2, "rate": 50, "basis": "estimate"}],
               "risk_margin": {"percent": 10, "basis": "assumption"}}, open(costs, "w"))
    pricing = os.path.join(d, "pricing.json")
    json.dump({"rule": {"base": 50, "per_system": 20, "per_employee": 2, "min_customer_saving": 0.2, "basis": "price list v1"},
               "measures": {"systems": 3, "employees": 25, "basis": "optum model"}}, open(pricing, "w"))
    base = [OPTUM, "ledger", "--invoices", csv, "--invoices", jl, "--deployment", dep, "--optum-costs", costs, "--pricing", pricing]
    r = subprocess.run(base + ["-f", "json"], capture_output=True, text=True)
    check(r.returncode == 0, f"optum ledger: {r.stderr[-300:]}")
    L = json.loads(r.stdout) if r.returncode == 0 else {}
    b = {x["tool"]: x for x in L.get("baselines", [])}
    check(near(b.get("crm", {}).get("monthly", 0), 120.0) and b["crm"]["months"] == 3 and b["crm"]["invoices"] == ["CRM-01", "CRM-02", "CRM-03"],
          f"the CRM's baseline: its three bills before April: {b.get('crm')}")
    fm = 1200 * 181 / 365 / 6  # Sep..Feb: 181 of the annual invoice's 365 days, over 6 months
    check(near(b.get("forms", {}).get("monthly", 0), round(fm, 2)) and b["forms"]["invoices"] == ["FC-2025"],
          f"the forms tool's baseline: its annual invoice spread by day ({fm:.2f}): {b.get('forms')}")
    check("shop" not in b, "a kept tool has no baseline")
    months = {m["month"]: m for m in L.get("months", [])}
    apr, may = months.get("2026-04", {}), months.get("2026-05", {})
    check(near(apr.get("saved", 0), round(fm, 2)), f"April: the forms tool saved (the CRM's last month still counts as live): {apr}")
    check(near(may.get("saved", 0), round(fm, 2)), f"May: the CRM still billed saves nothing yet: {may}")
    check(near(L["optum_costs"]["monthly"], 121.0) and L["optum_costs"]["from"] == "2026-03", f"Optum's costs: 10 + 2 x 50, +10%, from the first retirement: {L['optum_costs']}")
    check(near(apr.get("net", 0), round(fm - 121.0, 2)), f"net = saved - Optum's costs: {apr}")
    f = {x["finding"]: x for x in L.get("findings", [])}
    check(f.get("billed after it was retired", {}).get("month") == "2026-05" and f["billed after it was retired"]["invoices"] == ["CRM-05"],
          f"the CRM billed after it was retired: {f.get('billed after it was retired')}")
    check(f.get("invoiced by a vendor no system names", {}).get("vendor") == "MysteryAI", "a vendor nobody declared")
    p = L.get("price", {})
    check(near(p.get("monthly", 0), 160.0) and not p.get("capped") and near(p.get("old_bill_monthly", 0), round(120 + fm, 2)),
          f"the price: 50 + 3 x 20 + 25 x 2, under the old bill: {p}")
    check(near(p["internal"]["margin_monthly"], 39.0), f"the margin over Optum's costs, shown apart: {p.get('internal')}")
    json.dump({"rule": {"base": 500, "min_customer_saving": 0.2}, "measures": {}}, open(pricing, "w"))
    p2 = json.loads(subprocess.run(base + ["-f", "json"], capture_output=True, text=True).stdout)["price"]
    check(p2["capped"] and near(p2["monthly"], round(0.8 * (120 + fm), 2)), f"capped below the old bill, the customer saving 20%: {p2}")
    md = subprocess.run(base + ["-f", "md"], capture_output=True, text=True).stdout
    check("# Savings ledger" in md and "billed after it was retired" in md, "the report")
    with open(jl, "a") as fh:
        fh.write(json.dumps({"vendor": "ShopCo", "id": "eu-1", "date": "2026-05-02", "amount": 9, "currency": "EUR"}) + "\n")
    r3 = subprocess.run(base, capture_output=True, text=True)
    check(r3.returncode != 0 and "more than one currency" in r3.stderr, f"two currencies are refused: {r3.stderr[-200:]}")

    # An Excel export: a byte order mark, the date first, a quoted description over two lines, ".CSV".
    xl = os.path.join(d, "EXPORT.CSV")
    with open(xl, "w", encoding="utf-8-sig", newline="") as f:
        f.write('Date,Supplier,Invoice Number,Description,Total,Currency\r\n')
        f.write('2026-03-03,ShopCo,X1,"Monthly plan\r\nincl. add-ons, support",50,GBP\r\n')
        f.write('2026-04-03,ShopCo,X2,"Monthly plan",50,GBP\r\n')
    dep_xl = os.path.join(d, "dep_xl.json")
    json.dump({"systems": {"shop": {"vendor": "ShopCo"}}}, open(dep_xl, "w"))
    r = subprocess.run([OPTUM, "ledger", "--invoices", xl, "--deployment", dep_xl, "-f", "json"], capture_output=True, text=True)
    X = json.loads(r.stdout) if r.returncode == 0 else {}
    check(r.returncode == 0 and X.get("invoices") == 2 and X.get("invoices_skipped") == [],
          f"an Excel export (BOM, a two-line description, .CSV): both invoices read: {X.get('invoices')} {X.get('invoices_skipped')} {r.stderr[-200:]}")
    # Malformed invoices: skipped with their reason, never misread.
    bad = os.path.join(d, "bad.csv")
    with open(bad, "w") as f:
        f.write("Supplier,Invoice Number,Date,Period_Start,Period_End,Total,Currency,System\n")
        f.write("ShopCo,OK-1,2026-03-03,,,\"£1,234.50\",GBP,\n")
        f.write("ShopCo,BAD-DAY,2026-02-29,,,50,GBP,\n")           # 2026 isn't a leap year
        f.write("ShopCo,BAD-TAIL,2026-03-03xyz,,,50,GBP,\n")
        f.write("ShopCo,BAD-AMT,2026-03-03,,,125.00 USD,GBP,\n")
        f.write("ShopCo,BAD-NAN,2026-03-03,,,nan,GBP,\n")
        f.write("ShopCo,BAD-PERIOD,2026-03-03,2026-05-01,2026-04-01,90,GBP,\n")
        f.write("TwinCo,TW-1,2026-03-05,,,40,GBP,\n")              # TwinCo has two systems: which?
        f.write("TwinCo,TW-2,2026-03-05,,,60,GBP,twin_b\n")
    dep2 = os.path.join(d, "dep2.json")
    json.dump({"systems": {"shop": {"vendor": "ShopCo"}, "twin_a": {"vendor": "TwinCo"}, "twin_b": {"vendor": "TwinCo"}}}, open(dep2, "w"))
    r = subprocess.run([OPTUM, "ledger", "--invoices", bad, "--deployment", dep2, "-f", "json"], capture_output=True, text=True)
    check(r.returncode == 0, f"ledger on malformed invoices: {r.stderr[-300:]}")
    B = json.loads(r.stdout) if r.returncode == 0 else {}
    sk = " | ".join(B.get("invoices_skipped", []))
    for inv, why in (("BAD-DAY", "real day"), ("BAD-TAIL", "real day"), ("BAD-AMT", "plain number"), ("BAD-NAN", "plain number"),
                     ("BAD-PERIOD", "ends before it starts"), ("TW-1", "several systems")):
        check(inv in sk and why in sk.split(inv, 1)[1].split("|")[0], f"{inv} skipped, saying why ({why}): {sk}")
    check(B.get("invoices") == 2, f"two invoices taken: £1,234.50 and the one naming its system: {B.get('invoices')}")
    mar = next((m for m in B.get("months", []) if m["month"] == "2026-03"), {})
    check(near(mar.get("still_paid_for_kept_tools", 0), 1234.50 + 60), f"March: 1234.50 (not 1) for the shop, 60 for twin_b: {mar}")
    mixed = os.path.join(d, "mixed.csv")
    with open(mixed, "w") as f:
        f.write("Supplier,Invoice Number,Date,Total,Currency\nShopCo,M1,2026-03-03,50,USD\nShopCo,M2,2026-03-04,50,\n")
    r = subprocess.run([OPTUM, "ledger", "--invoices", mixed, "--deployment", dep2, "-f", "json"], capture_output=True, text=True)
    check(r.returncode != 0 and "no currency" in r.stderr, f"some invoices without a currency, others with one: refused: {r.stderr[-200:]}")

print("ledger: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
