#!/usr/bin/env python3
"""Weekly CRM catch-up: every shop customer the CRM doesn't have becomes a contact.

Written by someone who didn't know crm_sync.py exists (or didn't trust it), so it does the same job
over all pages, and the same helper is copied here. Both run; whichever goes first does the work.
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


def catch_up():
    added, page = 0, 1
    while True:
        batch = requests.get(SHOP + "/customers", params={"per_page": 100, "page": page}, auth=SHOP_AUTH,
                             timeout=60).json()
        if not batch:
            break
        for c in batch:
            email = (c.get("email") or "").strip().lower()
            have = requests.get(CRM + "/Contact", params={"maxSize": 1, "select": "id", "where[0][type]": "equals",
                                                           "where[0][attribute]": "emailAddress",
                                                           "where[0][value]": email}, auth=CRM_AUTH, timeout=60).json()
            if email and not have.get("total"):
                b = c.get("billing") or {}
                requests.post(CRM + "/Contact", json={
                    "firstName": c["first_name"], "lastName": c["last_name"], "emailAddress": email,
                    "phoneNumber": to_e164(b.get("phone")), "addressStreet": b.get("address_1"),
                    "addressCity": b.get("city"), "addressPostalCode": b.get("postcode"),
                    "addressCountry": "United Kingdom"},
                    auth=CRM_AUTH, headers={"X-Skip-Duplicate-Check": "true"}, timeout=60)
                added += 1
        page += 1
    print(f"crm catch-up: {added} customers added to the CRM")


if __name__ == "__main__":
    catch_up()
