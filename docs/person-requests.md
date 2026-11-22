# Personal data requests: `optum person`

One person's data across every tool, for an access request (export it) or an erasure request
(erase it, except what the law says to keep).

```sh
optum person --email ann@example.org [--phone "+44 7700 900001"] --source shop.customers.json --source crm.contacts.json ... \
  --key accounting.invoices.partner_id=accounting.partners --rules person-rules.json \
  -f json -o plan.json --export export.json

# after each system has carried out the plan:
optum person --email ann@example.org ... --rules person-rules.json --verify plan.json
```

Each `--source` is one tool's export, the same shape `optum link` reads: `{"tool", "records"}`.

## Finding the person

- **Holding the identity:** every record that holds the requested email or phone is theirs. This
  includes duplicates within one tool. `optum link` is cautious and links nothing through a key two
  records of one tool share; for erasure, missing a duplicate contact is the failure that matters.
- **Pointing at one of theirs:** a record that points at one of theirs through a declared id is theirs
  too, for example an invoice whose partner is theirs. The search repeats until nothing new turns up.
- **Ask:** some records are never erased on a guess. A person decides with `--theirs TOOL:ID` or
  `--not-theirs TOOL:ID`:
  - a record that holds the requested phone but a different email from the request's (a shared
    family phone, say);
  - a record that only shares another key with one of theirs.
- **Placeholders aren't identities:** values the rules write in place of someone's data
  (`erased@erased.invalid`, `Erased person`) never identify anyone.

Emails and phones are found and normalised exactly as `optum link` does it (`identity_keys`). Source
names may contain dots: `--key accounting.invoices.partner_id=accounting.partners` splits at the
source name that exists.

## The rules: the customer's

The company writes what happens to each source's records. Optum doesn't decide it.

```json
{"sources": {
  "crm.contacts":        {"action": "delete", "why": "their contact"},
  "accounting.partners": {"action": "anonymise", "fields": ["email", "phone"], "set": {"name": "Erased person"}},
  "accounting.invoices": {"action": "keep", "regulated": true, "keep_for": "6 years", "why": "a tax document"}}}
```

- **delete** removes the record.
- **anonymise** empties `fields` and overwrites the fields in `set`. Use `set` where a system won't
  accept an empty value.
- **keep** leaves the record as it is.
- **A regulated source is never deleted.** The rules are refused if they say otherwise.
- **A source without a rule is "ask".**
- **A warning,** if anonymising would leave a field that holds the requested identity.

## Two outputs, kept apart

- **The plan:** each record by tool and id, with its action, why, and how it was found. It holds no
  values. The identity appears only as a short hash. The plan has an id that two people approve
  (`optum audit approve`, stage "person request", step "erase PLAN_ID") before anything runs.
- **The export:** each of the person's records, whole. This is what an access request returns. A
  record still to decide isn't included until a person decides it's theirs.

## Carrying it out, and checking

Optum erases nothing itself. Each system's adapter carries out the plan's records for that system:
- **Every action is safe to repeat.** A delete of something already gone counts as done.
- **An erasure that stops half way is finished by running the same approved plan again,** never a new
  one. A new plan made after a partial erasure can miss records whose identity is already gone but
  whose other details aren't.

`--verify PLAN` reads every system's export again and checks the plan:
- everything to delete is gone;
- everything anonymised has its fields emptied or overwritten;
- everything to keep is still there;
- nothing else holds the identity, apart from kept records and records decided not to be theirs.

It exits non-zero unless everything checks.

## The drill: `testco/person_drill.py`

The drill runs one request on the running test company:

1. **Make a throwaway person:**
   - a shop account and a paid order, which the generated services invoice, making the person's partner
     in accounting;
   - a sign-up through the form, which the lists service keeps as a response and a lead, and which makes
     their CRM contact;
   - a throwaway "family member": a CRM contact with their own email and the person's phone.
2. **Export and plan:**
   - every system exported, then planned with `testco/person_rules.json`;
   - the family member comes back as "ask", the drill decides it isn't theirs, and plans again.
3. **Approve and erase:**
   - two approvals, from the test bench's approver;
   - each adapter carries out its records;
   - the lists service erases its own in one audited transaction (`POST /person/erase`).
4. **Verify.**
5. **Report what erasure can't reach.**

| Step | Result |
|---|---|
| plan | 7 records: 4 deleted (shop account, CRM contact, form response, lead); 2 anonymised (the order's billing and shipping details; the partner's contact details and name); 1 kept (the tax invoice) |
| the family member | asked, decided not theirs, left alone |
| check | 0 failed, 0 undecided |

What the drill found along the way:

- **A shared phone would have erased the wrong person.** The first version matched every record
  holding the requested phone, so the family member's contact was planned for deletion. It wasn't
  carried out only because the run stopped earlier. A record holding the requested phone with a
  different email is now "ask".
- **Declared ids broke on dotted source names.** `accounting.invoices.partner_id=...` split at the
  first dot, so the invoice wasn't found. This is fixed in `optum link` too.
- **The shop won't take an order without a billing email.** The rule overwrites it with an address at
  the reserved `.invalid` domain, which reaches no one.
- **An erasure that stops half way must be finished from its approved plan.** This is how the drill
  resumes now (`--person RUN`).

## What erasure doesn't reach yet

The drill measures these and reports them. It doesn't hide them:

- **Audit logs.** The lists service's file audit holds the email in 1 entry, and its hash-chained
  platform audit in 2 entries (`response_received`, `lead_created`). A hash-chained log can't be
  rewritten without breaking the chain. The fix belongs in the platform: audit entries keep a keyed
  reference to the person, never the email itself, so erasing the key erases the link.
- **Recordings.** The recorder pseudonymises emails, so none are in clear. A username made from the
  person's name (`erin.drill.<run>`) is recorded in clear in the harness's own calls. The recorder
  should treat logins as personal too.
