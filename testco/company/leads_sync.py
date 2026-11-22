#!/usr/bin/env python3
"""Hourly: new sign-up form responses become CRM contacts (if the CRM doesn't know the email) and a
row on the Leads tab of the shared spreadsheet, so marketing can see where people heard of us.

Written by marketing when the form went live. Remembers the last response it handled in
/data/leads_sync_state.json.
"""
import json
import os

import requests

from common import CRM, CRM_AUTH, FORMS, SHEETS, tool_tokens

STATE = "/data/leads_sync_state.json"


def crm_contact(email):
    found = requests.get(CRM + "/Contact", params={"maxSize": 1, "select": "id", "where[0][type]": "equals",
                                                    "where[0][attribute]": "emailAddress", "where[0][value]": email},
                         auth=CRM_AUTH, timeout=60).json()
    return found["list"][0]["id"] if found.get("total") else None


def sync():
    t = tool_tokens()
    last = json.load(open(STATE))["last_id"] if os.path.exists(STATE) else 0
    responses = requests.get(f"{FORMS}/tables/{t['forms']['table']}/records",
                             params={"where": f"(Id,gt,{last})", "sort": "Id", "limit": 200},
                             headers={"xc-token": t["forms"]["token"]}, timeout=60).json()["list"]
    added = 0
    for r in responses:
        email = (r.get("email") or "").strip().lower()
        if email and not crm_contact(email):
            requests.post(CRM + "/Contact", json={
                "firstName": r.get("first_name"), "lastName": r.get("last_name"), "emailAddress": email,
                "description": f"Signed up through the website form (heard via {r.get('how_did_you_hear') or 'unknown'})"},
                auth=CRM_AUTH, headers={"X-Skip-Duplicate-Check": "true"}, timeout=60).raise_for_status()
            added += 1
        requests.post(f"{SHEETS}/docs/{t['sheets']['doc']}/tables/Leads/records", json={"records": [{"fields": {
            "email": email, "first_name": r.get("first_name"), "last_name": r.get("last_name"),
            "source": r.get("how_did_you_hear"), "response_id": r["Id"]}}]},
            headers={"Authorization": "Bearer " + t["sheets"]["key"]}, timeout=60).raise_for_status()
        last = max(last, r["Id"])
    json.dump({"last_id": last}, open(STATE, "w"))
    print(f"leads sync: {len(responses)} new responses, {added} new CRM contacts")


if __name__ == "__main__":
    sync()
