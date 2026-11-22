# Linking records across tools

A company's tools each keep their own copy of a customer: the shop, the CRM, the help desk, the
payment provider, accounting. `optum link` finds which records are the same real-world person,
by identity only, never by coincidence (Phase 3's "Records match by identity" requirement in
[ROADMAP.md](ROADMAP.md), and the "Data moves by identity" check in
[plans/phase3.md](plans/phase3.md)), and says why for every link.

```sh
optum link testco/data/{shop,crm,helpdesk,payments,accounting}.json -o links.json
optum link testco/data/*.json -f md                      # a summary
optum link crm.json shop.json --key crm.shop_customer_id=shop
optum link ... --truth testco/data/ground_truth.json     # tests: precision and recall
```

A source is one tool's export, `{"tool": "<name>", "records": [{"id": ..., <fields>...}, ...]}`,
the shape of `testco/data/<tool>.json`. Ids are compared as text: `101` and `"101"` are one id.

## The rules

1. **Identity keys only.** Two records link when they share one of:
   - an **email address**, trimmed and lower-cased, and nothing more. Dots and `+tags` are kept:
     `john.smith@`, `johnsmith@` and `john+shop@` are different mailboxes at many providers;
   - a **phone number with its country code**, as `+` and digits (`+44 7797 853929`,
     `0044 7797 853929` and `+44 (7797) 853-929` are all `+447797853929`). A number written
     without one (`07797 853929`) is ambiguous, so it links nothing unless `--phone-country 44`
     says which country it is in;
   - a **declared external id**: `--key TOOL.FIELD=NAMESPACE` says that FIELD (dotted for nested
     objects) in TOOL's records holds an id of NAMESPACE. When NAMESPACE is a source's tool, that
     tool's records carry their own `id` in it, so `--key crm.shop_customer_id=shop` links a CRM
     contact to the shop customer with that id. Two fields declared with the same namespace (a
     loyalty number in two tools) link to each other.

   Names, addresses, totals and dates never link two records, alone or together. Two John Smiths
   at the same address, with the same order total on the same day, are two people until something
   that identifies them says otherwise.

2. **Which fields hold keys.** A value must have the shape (an email address, a phone number),
   and the field's name must say it's the record's own: `email`, `work_email`, `email2`,
   `billing.email`, `phone`, `mobile`, `billing.phone`, `phones[0].number`, `emails[1].address`.
   Fields are found anywhere in the record, nested objects and arrays included, and the evidence
   names the exact field. An email under another name names someone else, or is free text:
   `receipt_email` on a charge, `partner_email` on an invoice, `customer.email` on an order, an
   address in `notes`. Those are **references**: the report lists them, and they link nothing (an
   order isn't its customer; see "the same data in several places" in
   [diagnose.md](diagnose.md#the-same-data-in-several-places)). Phones are found by name only: a
   run of digits on its own could be anything.

3. **Transitive, but never two records of one tool.** Records sharing a key are linked, and links
   chain (union-find): the shop's record shares an email with the CRM and a phone with the help
   desk, so all three are one person. Two guards keep a chain from merging people:
   - a key held by **two records of one tool** can't tell them apart (a household phone, a shared
     inbox, a duplicate contact). It links nothing, not even to other tools (which of the two
     would it be?), and is reported as a conflict;
   - a cluster that would still hold **two records of one tool** is joined only through other
     tools' records, by different keys, so one of those keys is wrong and nothing says which. The
     whole cluster is held back as a conflict, with its links, for a person to decide; none of it
     is merged.

   A real duplicate inside one tool (the same customer entered twice) is therefore reported, not
   merged. That's on purpose: deciding which copy is right is a person's call.

4. **Evidence on every link:** the key's kind (`email`, `phone`, `id`), its value, and the record
   and field on each side. Each key is shown as a star from its first holder, so every record in a
   cluster is connected by links you can read. `--redact` replaces every value with a short keyed
   hash (`h:` and 12 hex digits of HMAC-SHA256), keyed by `$OPTUM_REDACT_KEY`, or by a random key
   when it isn't set: the same key gives the same hashes, so two redacted reports can still be
   compared. Record ids are not redacted.

`--key` is for ids that name a person in another tool. Declaring a field that points at another
record of the same tool (an order's `customer_id`, `--key shop.customer_id=shop`) makes the
customer and all its orders hold one key in one tool, which the first guard turns into conflicts
that link nothing.

## The output

JSON by default (`-f md` for a summary):

- `counts`: records, clusters, linked records, unlinked records, records held in conflicts;
- `by_tool`: per tool, its records, how many have an identity key, how many are linked, unlinked
  or held, and every email or phone field found, with its use (`identity`, `reference`, a phone
  without a country code, or a value that isn't what its name says);
- `clusters`: each with its records (`{tool, id}`) and its links (`key`, `value`, `a`, `b`, each
  side with its `field`);
- `conflicts`: keys on several records of one tool, and clusters held back, with why;
- `unlinked`: each record with why (no identity key; no other record shares its keys; its key is
  on several records of one tool);
- `score`, with `--truth`.

## Scoring (tests only)

`--truth FILE` takes the shape of `testco/data/ground_truth.json`
(`"people": {person: [{tool, id}, ...]}`) and adds pairwise precision and recall. A pair is two
records in one cluster; only records in both the truth and the sources, of the tools in the
sources, count. The score lists every **false link** (two people linked: the serious error), the
misses by reason with a sample, each side's keys shown, the numbers per pair of tools, and, when
the truth names them, how its planted traps came out. A miss is an abstention: two records of one
person with no identity key in common stay apart, which costs recall and never precision.

## Measured on the test company

All nine tool exports of `testco/data` (seed 1: 8,157 records, 2,157 of them people in the
ground truth; the rest are orders, charges and invoices, which carry their customer's email only
as a reference), in under 0.1 s:

| Sources | Precision | Recall | False links | Misses |
|---|---|---|---|---|
| all nine tools | 100% (4,407 of 4,407 linked pairs) | 100% (4,407 of 4,407 true pairs) | 0 | 0 |
| all but the CRM | 100% (2,747 of 2,747) | 99.89% (2,747 of 2,750) | 0 | 3 |

Every pair of tools scores 100% on both with all nine. The traps
([testco/README.md](../testco/README.md), "The data"):

- **Two John Smiths, spelled alike everywhere:** never linked. Each has his own email and phone,
  and the name is never a key.
- **Catherine Novak with two emails:** the shop knows `cathy.novak@...`, the other tools
  `catherine.novak6@...`. The shop's billing phone and the CRM's phone are the same number, so
  with the CRM in the sources her five records are one cluster, joined by that phone. Without the
  CRM, nothing that identifies her connects the two addresses: the shop's record stays apart from
  the other three, the 3 misses above, reported as "no shared identity key". Her name and city
  match, and that is exactly what isn't evidence.

The phones in the test data are all written with their country code; nicknames and dropped
letters in names don't matter, since names are never used. These numbers come from data whose
emails are spelled consistently across tools; real exports will have more abstentions (typos,
old addresses, national phone numbers), and the misses list is where to look.

`tests/tools/check_link.py` (ctest `testco_link`) generates the data fresh, runs this, and fails
below 99% precision, on any false link, on the John Smiths linked, or on Catherine Novak joined
without the CRM.
