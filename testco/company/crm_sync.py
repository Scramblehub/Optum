#!/usr/bin/env python3
"""Nightly CRM sync: new shop customers become contacts in the CRM, so sales can see them.

Written by sales ops when the CRM was bought. Looks at the 100 newest customers and adds those whose
email the CRM doesn't know yet. (It never fills the CRM's custom "Loyalty tier" field: the plan to
grade customers was dropped, the field stayed.)
"""
import requests

from common import CRM, CRM_AUTH, SHOP, SHOP_AUTH


def to_e164(phone, default_country="44"):
    """A phone number as +<digits>: spaces and punctuation out, a leading 0 becomes the country code."""
    digits = "".join(ch for ch in str(phone or "") if ch.isdigit() or ch == "+")
    if not digits:
        return None
    if digits.startswith("+"):
        return digits
    return "+" + default_country + digits.lstrip("0")


def known(email):
    found = requests.get(CRM + "/Contact", params={"maxSize": 1, "select": "id", "where[0][type]": "equals",
                                                    "where[0][attribute]": "emailAddress", "where[0][value]": email},
                         auth=CRM_AUTH, timeout=60).json()
    return bool(found.get("total"))


def sync():
    customers = requests.get(SHOP + "/customers", params={"per_page": 100, "orderby": "id", "order": "desc"},
                             auth=SHOP_AUTH, timeout=60).json()
    added = 0
    for c in customers:
        email = (c.get("email") or "").strip().lower()
        if not email or known(email):
            continue
        b = c.get("billing") or {}
        requests.post(CRM + "/Contact", json={
            "firstName": c["first_name"], "lastName": c["last_name"], "emailAddress": email,
            "phoneNumber": to_e164(b.get("phone")), "addressStreet": b.get("address_1"),
            "addressCity": b.get("city"), "addressPostalCode": b.get("postcode"), "addressCountry": "United Kingdom"},
            auth=CRM_AUTH, headers={"X-Skip-Duplicate-Check": "true"}, timeout=60)
        added += 1
    print(f"crm sync: {len(customers)} newest customers, {added} added to the CRM")


if __name__ == "__main__":
    sync()
