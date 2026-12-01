# The test company

A small online retailer made of open-source stand-ins for the ten services a company like it pays
for, its glue, and generated data with a known answer for everything
([plan](../docs/plans/phase3.md)). Optum unifies it in stages; this is where that's tested.

```sh
docker compose -f testco/compose.yaml up -d --wait   # start (first start: ~2 min, Odoo sets up)
python3 testco/smoke.py                              # each service answers as the glue will use it
python3 testco/generate.py                           # data for every tool, and its ground truth
docker compose -f testco/compose.yaml down           # stop (add -v to delete the data too)
```

Everything listens on `127.0.0.1` only, and only through **`observe`**, the recording proxy
(mitmproxy in reverse mode): the tools publish no ports of their own, so every exchange with them
is recorded in `recordings/<tool>.jsonl` with secrets redacted (credential headers, fields named
like secrets, Odoo's positional password) and personal data pseudonymised: emails, phone numbers,
names, address lines and postcodes become keyed tokens (the same person always gets the same
token, so linking still works; emails stay email-shaped), under a key in `keys/pseudonym.key`
(`python3 testco/observe/make_key.py`; never committed, mounted read-only into the proxy). With no
key, personal values are withheld (`[personal]`); each record says which (`"personal":
"pseudonymised:<key id>"` or `"withheld"`). That's what each tool's behaviour is learned from
(the [plan](../docs/plans/phase3.md): "Learning a tool we can't read"). Browser sessions saved as
HAR join them in the same format:

```sh
python3 testco/observe/har_import.py session.har --tool 127.0.0.1:8069=accounting --key testco/keys/pseudonym.key -o testco/recordings/
```

## Services so far

| Service | Stand-in | Port | Fate |
|---|---|---|---|
| Payments | stripe-mock 0.197 (Stripe's mock of its API; keeps no data, answers in Stripe's shape) | 12111 | kept |
| Accounting and tax filing | Odoo 18 with Invoicing (database `testco`, login `admin` / `admin`) | 8069 | kept |
| Automation glue | n8n 1.80 | 5678 | replaced in stage 1 |
| Web shop | WooCommerce 9.4 on WordPress 6.7 (API: `admin` / `testcoShopApiPassword00`, a fixed test credential) | 8080 | replaced in stage 7 |
| CRM | EspoCRM 9.3.11 on its own MariaDB (REST API: `admin` / `testcoCrmApiPassword00`, a fixed test credential) | 8090 | replaced in stage 6 |
| Shared spreadsheet | Grist 1.7.22 (one default staff identity; `load.py` makes its API key through Grist's own minimal login) | 8484 | replaced in stage 2 |
| Forms | NocoDB 2026.10.2, an Airtable-like tool: a public sign-up form over a Responses table (admin `admin@testco.example` / `testcoFormsPassword00`, a fixed test credential) | 8086 | replaced in stage 2 |

The other three (email marketing, scheduling, help desk) come next ([plan](../docs/plans/stages-3-7.md)). The two
tools' API keys are issued at load time and kept in `data/tool_tokens.json` (mode 0600, never committed), where the
company's scripts read them. EspoCRM was
chosen for the CRM: one small PHP image plus a MariaDB (Twenty needs a server, a worker, Postgres and
Redis), a plain REST API (`/api/v1/Contact`, HTTP Basic), and custom fields addable through the API.

## The data

`generate.py` writes `data/<tool>.json` for every tool (each with its own record ids and its own
spelling of people) and `data/ground_truth.json`: which records are the same person, which are the
same order. Deterministic for a seed. The traps for record matching:

- **two different people named John Smith**, spelled exactly alike everywhere: never one person;
- **one person with two emails** (Catherine Novak: the shop and the help desk know the second);
- nicknames and dropped letters in some tools; missing phones where a tool doesn't ask.

Every order is a shop order, a payment, and an invoice in accounting. Invoices are tax documents:
`"regulated": "tax"`, never merged or rewritten.

## Loading it into the tools

```sh
python3 testco/load.py                       # through the proxy, so it's recorded (~2 min)
python3 testco/check_regulated.py snapshot   # fingerprint every posted invoice
python3 testco/check_regulated.py verify     # later: exit 1 if any tax document changed
```

- **Accounting** becomes a UK company (GBP, VAT 20% included in prices, as shop prices are), with
  its customers and 2,000 **posted** invoices; every total matches its order.
- **Shop**: 8 products, its 302 customers and 2,000 completed orders (every total matches the
  ground truth; the two John Smiths are two customers). WooCommerce is slow to load: ~8 minutes.
- **Payments** (stripe-mock keeps nothing): 300 checkout calls, as recorded traffic.
- **Spreadsheet** (Grist): a document "Customer lists" with a VIPs tab (the 60 hand-kept rows, notes and all) and an
  empty Leads tab.
- **Forms** (NocoDB): a base "Marketing" with a Responses table holding the 125 past responses, and a shared
  "Sign up" form over it, which is where new sign-ups arrive.
- **CRM** (EspoCRM): the shop's 302 customers as contacts (the same people: the two John Smiths are
  two contacts, which EspoCRM's own duplicate check would refuse, so the loader skips it), and a
  custom Contact field, *Loyalty tier*, which nothing fills or reads. Idempotent: a marker account
  (not a contact) says it's loaded.
- `data/ids.json` maps each generated record to the id the live tool gave it, for checking what
  Optum finds against the ground truth. Optum never reads it, nor `ground_truth.json`.

Why `check_regulated.py`: Odoo locks a posted invoice's partner and date, but its API still lets
the total and line prices be overwritten. A tool's own locking isn't evidence that tax documents
are untouched; a fingerprint before a stage and a comparison after are.

## Retention and deletion

Recordings are kept for a set period and deleted on request, with proof:

```sh
optum recordings expire testco/recordings --keep-days 30 --audit audit.jsonl [--dry-run]
optum recordings delete testco/recordings --audit audit.jsonl --tool accounting   # or --before TIME, --client C, --all
optum recordings verify-deleted testco/recordings --audit audit.jsonl             # exit 1 if a removed line is back
```

Records are removed by their `"started"` time (records with no parseable time are kept, and counted);
each touched file is rewritten atomically (temp file, fsync, rename), so no removed record stays in
it. Each run appends one entry to the hash-chained audit log (`optum audit`) listing, per file, the
records removed, the SHA-256 of each removed line, a root hash over them, and the file's hash before
and after; no content goes into the log. It refuses to run if the log is broken. `--client` matches
a record's `"client"` field or its User-Agent header. Limits, honestly: a tool cannot reach copies it
didn't make. Backups, snapshots, shipped logs and SSD remanence are outside its guarantee, so the
company's backups of the recordings folder must expire on the same schedule.

## The company's glue

`company/` is the company's own code, the glue Optum analyses and, in stage 1, replaces:

| Part | Does |
|---|---|
| n8n flow "Orders to accounting" (every 5 minutes) | paid shop orders → an invoice in accounting (if none yet) → the order completed |
| `nightly_sync.py` | the same job, written before the flow and never switched off |
| `vip_report.py` | customers with five or more orders; copies two helpers from `nightly_sync.py` |
| `crm_sync.py` | nightly: the 100 newest shop customers → CRM contacts, if the CRM doesn't know the email |
| `crm_catchup.py` | weekly: the same job over every shop customer, written by someone who didn't know of `crm_sync.py`; copies its `to_e164` helper |
| `payments_webhook.js` (container `hooks`) | a "charge succeeded" event → the shop order paid |
| n8n flow "Abandoned cart reminder" | active, listening on a webhook nothing calls |
| `leads_sync.py` (hourly) | new sign-up form responses → a CRM contact if the CRM doesn't know the email, and a row on the spreadsheet's Leads tab |
| `vip_sheet.py` (weekly) | the VIP list (`vip_report.py`'s customers with five or more orders) into the spreadsheet by email, leaving staff's notes alone |

All of it calls the tools by internal names (`shop.testco.internal`, `accounting.testco.internal`,
...) that lead to the recording proxy, so every call is recorded and the same endpoint has the same
id whether n8n, Python or JS calls it.

```sh
sh testco/company/setup_glue.sh                                        # import and switch on the n8n flows
docker compose -f testco/compose.yaml exec driver python /driver/business_day.py --orders 20   # a day of trading
docker compose -f testco/compose.yaml exec company python nightly_sync.py                    # the company's nightly run
python3 testco/check_glue.py                                           # every new order: completed, one invoice
```

`driver/business_day.py` stands in for customers and Stripe (new orders, card charges, payment
events); it's kept out of `company/` because it isn't the company's code.

**What Optum finds** (`optum diagnose testco/company --adapter "python3 Core/adapters/n8n/optum_n8n.py"`,
answer key [expected_diagnosis.json](expected_diagnosis.json), checked by a ctest): the flow and the
nightly script doing the same job (overlapping glue: the same 3 endpoints), and the two copied
helpers (duplicated logic); and, for the CRM, `crm_sync.py` and `crm_catchup.py` doing the same job
(overlapping glue: the same 2 endpoints) with a copied `to_e164` (duplicated logic). The unused cart flow can't be seen from code; that's for the recorded
traffic, as is the CRM's unused *Loyalty tier* field (in the CRM's schema, in no request or
response value: planted waste in the tool, not in the code).

```sh
docker compose -f testco/compose.yaml exec company python crm_sync.py       # the nightly CRM sync
docker compose -f testco/compose.yaml exec company python crm_catchup.py    # the weekly catch-up
```

## Learning the tools' behaviour (`optum infer`)

```sh
optum infer testco/recordings --n8n testco/company/n8n -o specs/
```

From the recordings alone it writes a behaviour spec per tool (`specs/<tool>.spec.json`,
`specs/spec.md`): its operations (method and endpoint with ids folded to `{}`, or a JSON-RPC model
and action), how often each is called, by whom, with which statuses; the fields sent and received;
the resources and their fields; and the status changes seen (shop orders: pending → processing →
completed). And `observed.json`: findings only traffic shows, so far flows that never ran (the
abandoned-cart flow: its webhook was never called).

Two things keep the recordings honest:
- **who called:** the proxy records the calling container (`automation`, `company`, `hooks`,
  `driver`), so the n8n flow and the nightly script show up separately: both create invoices;
- **our own tools aren't the company:** loading, the smoke test and the checks send an
  `X-Optum-Harness` header, recorded as `harness` and left out of the specs; the business driver
  runs in its own container (`driver`), so its calls are the customers' and Stripe's.

## Stage 1: the automation glue, replaced (`feat/stage1`, rough)

The n8n flow and the nightly script turn a paid order into a posted invoice. Stage 1 replaces
both with an owned service, `owned/orders_service.py` (the `owned` container, port 7000), that
reacts to the payment event instead of polling. It goes through the five steps:

```sh
python3 testco/stages/stage1.py shadow      # Stripe sends to the old webhook and the owned service; the owned one only writes drafts
python3 testco/stages/stage1.py reconcile   # each draft against the invoice the old glue posted
python3 testco/stages/stage1.py switch      # needs 5+ agreeing orders, none differing, every check green
python3 testco/stages/stage1.py fallback    # one step back to the old glue; the owned service keeps shadowing
python3 testco/stages/stage1.py retire      # only once switched and green: n8n flows archived, n8n and the old webhook stopped
python3 testco/stages/stage1.py check       # orders, regulated, contract (below)
python3 testco/stages/stage1.py measure     # payment to posted invoice, old glue against owned service
```

**Approvals.** `switch` and `retire` need an approval by two different people (stage 1 changes
who writes the tax invoices), given with `python3 testco/stages/stage1.py approve switch --by Ana
--by Ben`: the checks run, and what the approvers saw is kept in the approval. An approval is for
one step, lasts 24 hours and is used once; the checks run before it's used, so a failing check
doesn't waste it. `fallback` never waits for one. Every step, approval and refusal goes into a
hash-chained audit log (`testco/data/stage1/harness-audit.jsonl`; `stage1.py audit` checks it, and
`optum audit head` gives the hash to keep somewhere else).

Between steps, run a business day (`docker compose -f testco/compose.yaml exec -T driver python
/driver/business_day.py --orders 8 --seed N`). The driver sends each payment event to every URL in
`data/stripe_endpoints`, which the steps rewrite: that's how the "Stripe" side is switched.

The checks, after every step:
- **orders:** every live order completed, with exactly one posted invoice of its total;
- **regulated:** the 2,000 fingerprinted tax invoices unchanged;
- **contract:** from the recordings, the owned service makes no write to accounting that the old
  glue never made, and creates invoices with the same fields (new reads are listed, not failed).

Every action the owned service takes is in `data/stage1/audit.jsonl` (what, when, before and
after); each step it takes checks first, so a retried payment event finishes the job without
doing anything twice.

**First run (2026-11-20):** shadow (8 orders, 8 agreeing), switch, a live day, fallback with a
day on the old glue, switch again, retire, a day without n8n: 84 live orders, every check green.
Payment to posted invoice: **0.25 s** median for the owned service against **96 s** for the n8n
flow (it polls every 5 minutes). The live day found a bug: invoices were created but not posted
(Odoo's `create` returns a list when given one), and a retry would have skipped them; fixed, and
the 8 orders recovered by replaying their events (they account for the owned service's 65 s
maximum).

Not yet: the owned service is written by hand from the spec, not generated; reconciling replays
recorded inputs only through live shadowing; and the platform pieces (backups, restore drill)
come with `feat/platform`.

## Stage 2: the spreadsheet and the forms tool, replaced (`testco/stages/stage2.py`)

The website's sign-up form posts to the forms tool; every hour `leads_sync.py` turns new responses
into CRM contacts and Leads rows; every week `vip_sheet.py` rewrites the VIP list, where staff keep
notes. Stage 2 replaces both tools and both scripts with one owned service,
`owned/lists_service.py` (container `owned-lists`, port 7200, its own database `lists` on the
platform): a sign-up is kept, its person's CRM contact found or made, one lead per person; the VIP
list is computed from the shop's orders every 10 minutes with staff notes kept on it.

```sh
python3 testco/stages/stage2.py import      # the tools' records moved in by identity (optum link), once
python3 testco/stages/stage2.py shadow      # the form posts to both; the old tools count
python3 testco/stages/stage2.py day --seed N  # sign-ups, VIP notes, orders; then the company's scheduled scripts
python3 testco/stages/stage2.py reconcile   # each shadow sign-up against what the old glue did; the VIP lists
python3 testco/stages/stage2.py switch      # needs 5+ agreeing sign-ups, none differing, the VIP lists equal, every check green
python3 testco/stages/stage2.py fallback    # the old tools count again; nothing lost (written through while live)
python3 testco/stages/stage2.py retire      # the spreadsheet (.grist and JSON) and the responses archived; the tools stopped
python3 testco/stages/stage2.py check       # leads, vips, identity, regulated, contract
python3 testco/stages/stage2.py resend-failed   # sign-ups the form saw fail, sent again under the same id
python3 testco/stages/stage2.py measure     # sign-up to CRM contact, old glue against owned service
```

**One owner per step.** In shadow the old tools hold the data: the form posts to both, the owned
service keeps the sign-ups and works out what it would do to the CRM (only reading it), and follows
the staff's notes in the spreadsheet every minute. Live, the owned service holds them and the old
tools follow: each response is written through to the forms tool and each note and VIP to the
spreadsheet, so the fallback finds everything there (the old leads script then makes no second
contact: it finds the one the owned service made). After retire nothing follows.

**The import, by identity.** `import` exports the spreadsheet's VIPs, the form's responses and the
shop's customers, links them with `optum link` (email, phone with country code; never names), scores
the links against the ground truth (in the live tools' ids, through `data/ids.json`: Optum itself
never reads either) and moves every record with an identity key into the owned service, once. The
checks keep its precision ≥ 99% with no false link.

**The checks**, after every step:
- **leads:** every sign-up kept (in the forms tool or the owned service), its person exactly one CRM
  contact: existing customers signing up never get a second one, and an email typed with a capital
  and a stray space is still the same person;
- **vips:** where the VIP list is kept now, it equals the shop's customers with five or more
  completed orders (the spreadsheet holds counts as text: compared as numbers), with every note
  staff wrote;
- **identity**, **regulated** and **contract** (the owned service's CRM writes and contact fields
  within the old glue's, from the recordings).

Approvals: two people for switch and retire (personal data moves); on the test bench, `--test-bench`
uses the automated approver, in a separate test-bench log, marked as such.

**First run (2026-11-21):** import (139 responses, 264 VIP rows; link precision 1.0, recall 0.979, no
false link), shadow with two days (16 sign-ups agreeing, the VIP lists equal), switch, a live day,
fallback with a day on the old tools, switch again, a live day, retire, two days after: 62 sign-ups
by 59 people, each one CRM contact; 251 VIPs; 17 staff notes kept; every check green at every step.
Sign-up to CRM contact: **1.56 s** median for the owned service; the old glue's **7 s** here is only
how soon the scripted day ran it (it is hourly in the company).

The retire found a bug: the owned service kept writing through to the tools it had just retired,
so the first day after retire failed 8 sign-ups (kept, but answered 500). Fixed (nothing follows
after retire), and the 8 recovered by `resend-failed`: each finished once, as its claim allows.
Two learning gaps in the core showed up too and are fixed: generated ids such as Grist's document
ids weren't folded in endpoints, and a generic last segment (`/tables/VIPs/records`) named the
resource "records" instead of the table.

**Known limits** of the lists service, as built for the test company:
- **Its endpoints have no sign-in of their own.** They're reachable only on the compose network and
  through the proxy on 127.0.0.1. A real company's would sign in through its own identity provider,
  with the access policy its IT and security apply ([services-for-teams.md](../docs/plans/services-for-teams.md)).
- **Retention:** declared in [owned/lists_retention.json](owned/lists_retention.json) (leads and
  responses two years; the VIP list while the customer lasts), checked by a dry run, not yet drilled.
- **Erasing one person on request (GDPR)** waits for the platform's next slice.

**A leak the stage found, and fixed:** NocoDB passes its API key in an `xc-token` header (and a
session in `xc-auth`), which the recorder's fixed list of credential headers didn't know, so the
key went into the recordings unredacted. Grist's key went in too, in the body of the call that made
it. The recorder now judges header names by the same secret-word rule as fields, and redacts a bare
body from any endpoint that issues credentials (`check_observe.py` covers both). The 51 lines recorded before the
fix (50 in `forms.jsonl`, 1 in `sheets.jsonl`) were scrubbed with the user's approval: only the key
values changed, each file was rewritten atomically, and the hash-chained `data/recordings-audit.jsonl`
holds the lines changed, with each line's and each file's hashes before and after (never the keys).

## Before and after (`testco/before_after.py`)

```sh
python3 testco/before_after.py      # writes data/before_after/{stage1,stage2,both,places}.md and .json
```

Slices the recordings at each stage's shadow and retire, declares the deployment as it was in each
period (a system retired later still paid for), leaves retired glue out of the code, and compares
with `optum model --compare` ([docs/simplicity.md](../docs/simplicity.md)). Places a customer is
kept are measured from what the systems hold, not from traffic: every system's people linked by
`optum link`, the same live shop, CRM and accounting on both sides.

| | Before stage 1 | After stage 2 |
|---|---|---|
| services paid for | 8 | 5 |
| glue components | 7 | 2 |
| lines of glue | 191 | 66 |
| automation flow nodes | 10 | 0 |

| Places a customer is kept (stage 2) | Before | After |
|---|---|---|
| systems holding people | 5 | 4 |
| most places one person is kept | 5 | 4 |
| people kept in 5 places | 71 | 0 |

The traffic-based figures (systems seen keeping customers, integrations) depend on how long each
window was watched, and the windows here are minutes against a day: `optum model --compare` warns,
and they are left out of this table.

## A stage's proposal (`optum proposal`)

The proposed layout of a stage, set against today's, for the suite to draw: the systems (kept, retired
by this stage, retired earlier, new), each service's flow next to what the old glue does now, and the
numbers with their basis. Assembled from Optum's own outputs; Optum proposes no frontend. Stage 2's:

```sh
B=testco/data/before_after     # from testco/before_after.py: the models and the link reports
optum proposal --stage "stage 2: the spreadsheet and the forms tool" --before $B/model-between.json \
  --after $B/model-now.json --plan testco/generated/leads.plan.json --replay leads.replay.json \
  --cost stage2.cost.json --link-before $B/link-before.json --link-after $B/link-after.json \
  --retire sheets --retire forms --hand-built "lists service=py:vip_sheet" -f json -o proposal.json
```

What it shows for stage 2:
- the leads service's flow: today the CRM search, the contact made only when the search found nothing,
  and a row on the spreadsheet; proposed, the same two CRM steps, with the row kept in the service's own
  store because the spreadsheet is retired;
- 38 of 38 sign-ups agreeing on replay;
- services paid for 7 → 5 and lines of glue 100 → 66 (measured); the most places one person is kept
  5 → 4 (holdings); the cost case's figures, marked illustrative.

**Data: what can stop being stored twice.** With `--deployment` (for its regulated records), every
record a plan step creates is classed by where its fields come from in the plan:
- **a pure copy** of the case record (copies and constants only);
- **derived** from it (templates or lookups too);
- **holding data of its own** (a value the plan can't explain).

A pure copy kept in the service's own store is proposed as a reference to the case record instead. A
copy a kept system needs to work stays there, linked by identity, with the kept system owning its
fields. A regulated record is never merged or rewritten. On stage 2:
- the Leads row is a pure copy (5 of 5 fields from the form response): keep the response's id instead;
- the CRM contact is derived from the response, but the CRM needs it: it stays;
- the lists service, built by hand, has no plan to class its records: give it one.

On stage 1, the tax invoice is derived from the order, and regulated: never merged. With `optum link`
reports, the proposal also lists the pairs of systems that hold the same people (after stage 2: the
CRM and the owned lists service share 303), which is where references would cut copies.

**Optimizations: beyond like-for-like.** The proposed layout does exactly what the old glue did, so the
replay can prove it. Changes beyond that are listed apart, each with its evidence, what it needs and its
status. None is in the layout: each is a choice, trusted only once a replay of the changed service
agrees. Found from the plans and the model:
- **start on the event, not a poll:** the leads glue polled the forms tool (4 reads, a median 225 s
  apart here; hourly in the company); the orders flow's work followed the payment webhook in 14 cases;
- **combine search and create:** the CRM contact is made only when the search found nothing (18 and
  20 cases): one create-if-missing call, if the CRM offers one;
- **a read nothing uses:** a read no later step looks up, branches on, or guards with. It may still be
  a guard for a case the recordings never show, so it's a question for a person, not a removal. A read
  carrying the same natural key as a later write (the orders flow's invoice count by "order {id}",
  before the invoice is created with that ref) is a guard, as `optum generate` treats it, and isn't
  listed. The test company's plans have no unused read;
- **the same work, done more than once:** the n8n flow and the nightly script each do billing, setting
  orders completed and the shop-to-accounting sync. The webhook, which only sets orders to processing,
  splits the lifecycle with them and isn't counted as a duplicate.

Without `--after` (before a stage has run), the numbers are projected from the plans and the
retirements, and they matched what stage 2 later measured. A component the stage leaves in place that
still uses a retired system is flagged. Without `--hand-built "lists service=py:vip_sheet"`, stage 2's
proposal says `py:vip_sheet` still writes to the spreadsheet it retires.

## The loop back (`testco/loop_back.py`)

After a stage, learn the company again, including the services the stages built, and find the next
round of waste ([docs/loop-back.md](../docs/loop-back.md)):

```sh
python3 testco/loop_back.py     # testco/data/loop_back/next-before.md, next-after.md, and the models
```

Two rounds: before stage 2 (stage 1's built services, with the leads plan) and after it (every built
service). Each built service is copied into the code under its own name, and the deployment gains its
`runs` and `built` entries. After stage 2, the new findings are all in what the stages built:
- **The lists service's sweep:** it re-reads every completed order every ~10 minutes, about 2,200
  reads against 14 shop writes.
- **Three stage-1 services left running that write nothing:** before stage 2 they did the same billing
  work as the lifecycle service. That duplicate is gone, but the services weren't stopped.
- **The lists service's write-through to the retired forms tool.**

Still there: the unused marketing subscription and four services used for under 20% of what they offer.

## A personal data request (`testco/person_drill.py`)

Export and erase one throwaway person across every system, keeping the tax invoice by law
([docs/person-requests.md](../docs/person-requests.md)):

```sh
python3 testco/person_drill.py              # testco/data/person/<run>/: plan, export, check
python3 testco/person_drill.py --person RUN # finish an erasure that stopped, from its approved plan
```

The drill:
1. Makes the person through the company's own paths: a shop order the generated services invoice, and
   a form sign-up. It also makes a throwaway family member sharing their phone.
2. Plans with [person_rules.json](person_rules.json). The family member is asked and decided not theirs.
3. Approves with two people, then each adapter carries out its records. The lists service erases its own
   in one audited transaction (`POST /person/erase`).
4. Verifies, then has every platform service forget the person. It then checks that nothing still
   names them: the audits, the lists service's log, the recordings, and its own files. All were 0 on
   the last run.

## The exit drill (`testco/exit_drill.py`)

Can the company run what Optum built without Optum? The drill hands over everything and proves it.
- **The bundle:**
  - each owned and generated service's code and migrations;
  - the platform library;
  - a dump of each database;
  - the audit chains, with a standalone verifier;
  - a compose file and a runbook;
  - a manifest of hashes.
  
  The customer fills in its own secrets in `.env`.
- **The clean room:** the bundle is unpacked somewhere new and run as its own project and network.
  It's checked for:
  - nothing pointing back to Optum or holding a secret;
  - every table restored identically;
  - every audit chain verifying with its head matching;
  - every service running and serving its data.

```sh
python3 testco/exit_drill.py    # testco/data/exit/<run>/: bundle.tar.gz, MANIFEST.json, report.json
```

Its first run found the owned services importing the company's `common.py`, which kept credentials
in code. They now read their configuration from the environment, as the generated services do, and
refuse to start without their secrets.

## Recording real SaaS: the egress recorder

For the [SaaS plateau loop](../docs/plans/saas-plateau.md), calls to real SaaS on the internet go
through a forward proxy, `observe-egress`:
- **Only listed hosts are recorded:** those in `allow_hosts`, each named as a tool in `EGRESS_TOOLS`
  (today `api.stripe.com` → `stripe`). They're decrypted, redacted and pseudonymised like every other
  recording.
- **Every other host passes through untouched,** never decrypted, never recorded.
- **Its certificate authority** is generated in the git-ignored `testco/secrets/mitmproxy/`, and only
  the scenario trusts it.

```sh
docker compose -f testco/compose.yaml --profile egress up -d observe-egress   # 127.0.0.1:8888
# a client: proxy http://127.0.0.1:8888, trusting testco/secrets/mitmproxy/mitmproxy-ca-cert.pem
```

## Kept services: the adapter toolkit (`testco/kept_drills.py`)

When a SaaS stays, Optum's services live beside it through `optum_platform.kept`
([docs/plans/kept-services.md](../docs/plans/kept-services.md)). It provides:
- webhooks deduped as hints, with a changed-since reconcile as the source of truth;
- echo suppression that never skips a person's edit;
- backoff by the vendor's own limit headers, and a daily budget;
- sagas with compensation, and contract and version checks.

```sh
python3 testco/kept_drills.py   # inbox, reconcile, echo, budget, saga: on throwaway orders and a scratch database
```

## What could go: `optum model`

```sh
optum model testco/company --adapter "python3 Core/adapters/n8n/optum_n8n.py" \
  --recordings testco/recordings --n8n testco/company/n8n --deployment testco/deployment.json
```

From the company's code (static facts), the recordings (observed facts) and
[deployment.json](deployment.json) (what runs where: declared facts), it works out what each
component does to which data, and classes it, with the reasons:

| Component | Class | Why |
|---|---|---|
| payments webhook | essential | only it marks orders paid (sets status processing) |
| abandoned-cart flow | independently removable | never ran in the recorded window; nothing depends on it |
| orders-to-accounting flow | independently removable | the nightly script makes every write it makes, with the same invoice fields; *mutual*, so keep one of the two |
| nightly script | independently removable | the same, the other way round |
| `common.py` | not a component | shared code; reaches no system itself |
| VIP report | unknown | it only reads; whether anyone uses what it prints can't be seen |
| accounting (system) | essential | holds the regulated tax invoices |

Each conclusion names its evidence and its weakest kind (a conclusion that needed the declared
deployment is never more certain than "declared"), keeps the four kinds of equivalence apart
(functional, data, behavioural: not claimed without a replay, operational), and lists the inputs
it rests on by content hash: `optum model --check model.json` shows which conclusions went stale
when a file changed. The answer key is checked by a ctest (`testco_model`) on hand-made recordings.

**Workflows.** The same command reads the recordings as a process: every write is tied to the
order it belongs to (by the record's own id, a field named `order_id`, or text such as `ref:
"order 41"`, which is weaker, and every link says which), and each order's steps in time order
become the paths orders take, with case counts and the median time of each transition. On the
first run's recordings: 60 orders. The old glue's path (webhook marks the order paid, then the
n8n flow invoices it, posts it, completes the order) and the owned service's are both there, as
are the rehearsed fallback and the replayed bug orders. The n8n flow's polling shows up as the
slowest transition.

**Capabilities.** On top of the workflows, the model names what the business gets done, matched by
structural signatures (what is done to which data, tied to the order), never by names: *billing*
(an invoice of a regulated kind created and posted per order) is implemented twice, by the n8n flow
and the nightly script; the *orders lifecycle* is split between the webhook (processing) and the
glue (completed); *shop → accounting synchronisation*; *reporting* (the VIP report). Shared code
and the never-run cart flow match none and stay unclassified.

Two more kinds of evidence, both from the recordings only. **Amount agreement** for billing: the
order's total (the numeric field the order records carry, constant across its writes and reads) is
compared with the invoice's amount (the sum of quantity × unit price over its lines, or nothing if
the lines are not unambiguous), within 0.01 since the shop's prices include VAT; each
implementation reports "amounts agree in N of M cases" with the disagreeing cases listed, or
"amounts not observable". On the recorded company, the 25 invoices the n8n flow created and the 5
from the nightly script all match their orders' totals (so do the owned service's 33 and the
driver's 6). **Implementations outside the analysed code**: an actor in the traffic that is not a
component (the owned service, the driver) but whose observed actions match a signature is listed
under the capability as `outside_the_code`, with who it is from the deployment's actors, kept
apart from the implementations. Only billing and the lifecycle can be matched from the actions
observed per order. The owned service bills 33 orders and the driver 6 (the load scripts bill
directly); the unattributed `company` client appears as setting orders pending.

**The console.** One page over all of the above:

```sh
optum model testco/company ... -f json -o model.json
optum console model.json --stage testco/data/stage1/state.json --audit testco/data/stage1/harness-audit.jsonl -o console.html
```

Open `console.html` in a browser: an overview (what could go, capabilities, the workflow, the audit
chain), each component's class with its evidence and the files it rests on, the capabilities, the
orders' process map (hover a line for its median time; a table view for every number), and the
stage's steps with its audit log. The data is in the page: no server, nothing fetched or sent.
With `--cost`, `--replay` and `--generated` it also shows the business case (each line with its
basis, what would flip the decision), the replay proof, and the generated services with their plan,
answers and approvals (a test-bench approval is marked as one).

**The builder's suite.** For whoever builds the company's new screens:

```sh
optum suite --model model.json --recordings testco/recordings -o suite/
python3 suite/mock_server.py      # a mock back end on 127.0.0.1:8099
```

`suite/index.html` shows what's used today (every operation, how often and by whom), the entities,
each lifecycle with the actions possible in each state (orders: pending → processing → completed),
and what never ran. `openapi.json` and `types.ts` describe the operations in use. The mock serves
pseudonymised records only and refuses a status change the recordings never showed (409).

## The platform standards (`feat/platform`, first slice)

What a spec can't show is filled by standards, the same for every service Optum builds
(`Core/platform/python/optum_platform`; the plan: [phase3.md](../docs/plans/phase3.md), "What we
can't see"). The owned orders service now runs on them, with its own Postgres database
(`owned-db`):

- **storage:** every write in a transaction;
- **idempotency:** each payment event claimed once (`charge <id>`); a duplicate arriving while it's
  being handled is told 409 (retry), one arriving after gets 200 and changes nothing; a failed
  attempt releases its claim, and a claim whose holder died is taken over after two minutes;
- **audit:** an append-only, hash-chained table written in the same transaction as the change (who,
  what, before, after), in `optum audit`'s format;
- **migrations:** versioned, each with a way back (`NNNN_name.up.sql` and `.down.sql`);
- **backups:** a dump, restorable into a scratch database.

Each is proved by a drill on the running company, on throwaway records only:

```sh
python3 testco/platform_drills.py all
```

| Drill | Result on the first run |
|---|---|
| kill a process mid-write | nothing of the transaction landed; the audit chain intact |
| the same payment event 3× at once, then once more | answered 200, 409, 409, then 200; one posted invoice, the order completed once |
| back up, keep writing, restore | the restore equals the database at the backup, table by table |
| every migration down, then up, on a copy | the schema identical |
| the audit table, exported | `optum audit verify`: chain intact |

### Second slice (`feat/platform-2`)

- **revert one change:** a row change audited with its table and key (the orders service does this
  for `handled_orders`) can be undone with `Platform.revert(seq, actor, reason)`: the row goes back to
  `before` in one transaction that also audits the revert (naming the reverted seq). If the row is no
  longer as that change left it, the revert is refused and says what changed.
- **retention per record type:** a small declared policy per service
  ([`owned/retention.json`](owned/retention.json): table, `keep_days`, `date_column`, `regulated`),
  applied with `Platform.apply_retention(policy, actor, dry_run)`. Regulated tables are never
  touched, nor the platform's own tables; each deletion is audited by count and row keys, never content.

| Drill | Result on the first run |
|---|---|
| bulk edit of 4 throwaway rows in one transaction, revert 1 | only that row changed back; the other rows, other tables and earlier audit entries unchanged by digest; chain intact; a row edited since was refused, naming the change |
| rows aged in a scratch restore of the database, retention applied | dry run deleted nothing; apply deleted exactly the 3 rows past 730 days; a regulated table with old rows untouched; live database unchanged |

Limits: revert handles one row per audit entry (a bulk edit is reverted entry by entry, and the
caller picks which); the audit must have been written with table and key (older entries are
refused); retention keys are dates in one column per table; there is no legal-hold or per-person
erase yet (GDPR is a later slice).

Still to come from the plan: point-in-time recovery, roles, GDPR export and erase, encryption and
secrets checks, alerts.

## A plan for a replacement (`optum plan-service`)

The first step of generating a replacement (`docs/plans/generator.md`, slice G1): before any code,
what it must do, from evidence only.

```sh
optum plan-service --model model.json --recordings testco/recordings --deployment testco/deployment.json \
  --target n8n:orders-to-accounting
```

On the test company's recordings (25 orders, all on one path) the plan for the n8n flow is what the
hand-written owned service does, field by field: check for an invoice by `"order " + id` (so one per
order); search the customer by the order's billing email; create the invoice with that customer,
`move_type` `out_invoice`, `ref` `"order " + id` and one line per order line (name, quantity, price
copied); post it; mark the order completed. Every source says how many orders support it. Three
questions, and only three: the tax is a hard-coded record id (3) where it should be found by a
stable key; a customer search that finds nothing was never seen (create, skip or stop?); and the
work follows the payment webhook, so it could run on that event instead of every 5 minutes.

Calls are tied to orders by evidence (an order's own id, a value only it has, text mentioning it, a
record created for it, or a search whose result its next call uses); each step sees only what was
known before it; and a value is only a copy or lookup if its source varies (a field that is always 0
explains nothing). Pseudonymised recordings give the same plan. Checked by the `testco_plan` ctest.

**Other kinds of case.** Not every component works on orders. The plan says which kind of record
its cases are and why (`case_choice`): named with `--case "forms records"`, or by evidence (the
collection the target itself reads whose records' unique values turn up in its later calls),
else the model's workflow case. Records are found in common API shapes (ids under `id`, `Id` or
`ID`; lists bare or wrapped under `list`, `records`, `data`, `items` or `results`; spreadsheet rows
`{"id", "fields"}`), query parameters and a request's own `x-` headers are values like a body's,
and a write that happens only when an earlier search found nothing is a branch of one path, not a
second path (docs/plans/generator.md, "Case kinds").

```sh
optum plan-service --model model.json --recordings testco/recordings --deployment testco/deployment.json \
  --target py:leads_sync
```

Stage 2's leads script (38 sign-up form responses in the recordings, all on the main path) plans as
what it does: `forms records` by evidence (the values of 38 of the 38 responses it read turn up in
its later calls); search the CRM with the response's email (`query.where[0].value`, a copy); create
the contact **only if the search found nothing** (made for 18, skipped for the 20 the CRM knew),
with `firstName`, `lastName` and `emailAddress` copied and `description` the pattern
`Signed up through the website form (heard via {record.how_did_you_hear})` (and the header
`x-skip-duplicate-check: true`); append the Leads row with the response's fields and
`response_id` copied from its `Id`. Two questions: the branch (confirm the rule), and the trigger
(nothing in the recordings starts it; it read the responses table 4 times). The script trims and
lower-cases each email; the recorder does the same before it pseudonymises, so these recordings
can't show it and the plan says copy. Where the recordings do show it (the `testco_plan_cases`
fixture), the copy is said to be trimmed and lower-cased, and generated so. Its plan:
[`testco/generated/leads.plan.md`](generated/leads.plan.md).

## The function store (`optum store`)

The generator copies proven code rather than writing new logic (docs/plans/generator.md). The store
starts with the company's own duplicated helpers:

```sh
optum store harvest testco/company --store testco/store --recordings testco/recordings \
  --adapter "python3 Core/adapters/n8n/optum_n8n.py"
optum store list --store testco/store
optum store verify --store testco/store --code testco/company
```

From diagnose's duplicated-logic findings it takes each pure helper (no calls to other systems,
files, the environment or the company's other modules; anything else is refused, with the reason),
with only the imports it uses. Every copy is run on the same inputs (examples from pseudonymised
records only, with upper-case and padded variations, plus empty and missing values); copies that
give the same outputs become one entry: `clean_address`, `normalize_email` and `to_e164`, each from
two copies. An entry keeps the code, the cases (its behaviour, pinned), both sources with content
hashes, who calls it, and its origin: in-house entries are listed before third-party ones. `verify`
re-runs the cases and flags an entry whose source has changed since.

A limit to know: pseudonymised values lose their format (a phone number becomes a token), so the
cases of a format-sensitive helper such as `to_e164` pin its behaviour on odd input rather than on
real phone numbers; format-preserving pseudonyms would fix that.

## Generating the replacement (`optum generate`)

From the plan, a person's answers (`testco/stages/stage1-answers.json`: the plan's three questions,
how to reach each system, how to read one order) and the function store:

```sh
optum generate --plan plan.json --hash                              # the hash two people approve
optum audit approve LOG --stage plan:n8n:orders-to-accounting --step <hash> --by Ana --by Ben
optum generate --plan plan.json --answers testco/stages/stage1-answers.json --audit LOG \
  --store Core/store -o generated/
```

It refuses without two approvals of that exact plan, or while a question has no answer. The service
it writes runs on the platform (an idempotency claim per payment event, an audit entry per order),
reads the order by id, waits until it's "processing" (the plan's precondition), finds the tax by
name and creates a missing customer (the answers), then does the plan's five steps, the invoice's
creation and posting guarded by the check for an existing one (one per order). Every value carries
a comment with its source and support; credentials come from the environment; `MODE=shadow` (the
default) records each write as a draft instead of making it. The `testco_generate` ctest runs the
generated code with stand-in clients: its accounting calls for an order equal the ones the n8n flow
was recorded making for it.

**A polling service.** For the leads script (`testco/stages/leads-answers.json`; generated into
`testco/generated/leads`) the trigger answer is `{"poll": ...}`: the service reads the responses
table every hour for responses after its cursor (`where=(Id,gt,{last})`), claims each by its id,
does the work, and moves the cursor past it only once it is done (a failure is retried by the next
poll; a migration adds the cursor's table). The work: read the response by id, search the CRM by
its email (query parameters from the plan), create the contact only if the search found nothing
(`found()`: a count, or a list bare or wrapped, the plan's rule), append the Leads row. REST
systems can send credentials as headers (`headers_env`: the forms tool's token, the spreadsheet's
bearer key); the store's `rest_json` takes query parameters and headers.

## Stage 1, generated (`testco/stages/generated.py`)

The same stage, with the replacements Optum generated (`testco/generated/`: each service with its
plan, answers and provenance) instead of the hand-written owned service: the generated **webhook**
marks orders paid (its plan: the event's charge id, a pending order), the generated **orders**
service invoices and completes them (five steps, one invoice per order). The owned service stays
as the fallback.

```sh
python3 testco/stages/generated.py shadow    # generated in shadow (drafts), owned live
python3 testco/stages/generated.py compare   # the generated webhook's drafts against what owned did
python3 testco/stages/generated.py switch    # needs two approvals in testco/data/testbench-audit.jsonl
python3 testco/stages/generated.py fallback  # no approval: back to owned
python3 testco/stages/generated.py check
```

First run (2026-11-21): in shadow the generated webhook's drafts equalled what the owned service did
on 5 of 5 orders (the generated orders service can't be shadowed beside the owned one, which
finishes each order at once; it was proved live, and its calls already matched the old flow's in
the `testco_generate` test). Switched live: a business day with every check green, the contract
showing the same writes and invoice fields as the old glue; a rehearsed fallback with a day on the
owned service; switched back, another day, all green: 117 orders, each with one posted invoice.

**The test bench.** The plans and the switch were approved by the test bench's automated approver
(`optum audit approve-test`), as asked for the test company: it writes only into a log declared as
a test-bench log when it was created (`optum audit init-test-bench`), its approvals count only where
a caller explicitly accepts them on such a log (`--test-bench`), and generated code approved this way
says so in its header. A real company's plans and switches need two people.

The driver delivers payment events like Stripe: an endpoint answering 409 or 5xx gets the event again
with backoff.

## Replaying recorded days (`optum replay`)

The first slice of the what-if layer: recorded days run again through a candidate, against a mirror
built from the recordings, and compared order by order with what the old component wrote.

```sh
optum replay prepare --model model.json --recordings testco/recordings --deployment testco/deployment.json \
  --target n8n:orders-to-accounting -o mirror.json
optum replay run --service testco/generated/orders --mirror mirror.json
```

Each order starts from the state the old component started from (its record as known just before
the old component's first step) and its recorded payment event. Reads are answered from the
recordings (the order by id from its snapshot; any other read from a recorded response to the same
call, by any client, with the same query parameters; where the same call was recorded more than
once, the response recorded when the old component made it for that case); a read they can't
answer makes the order **not covered**, never passed. Writes are captured, not made, and answer
what the old component's matching write got back. Nothing is sent to any system.

The same for a case that isn't an order: the generated leads service replays **38 of 38** recorded
form responses as equivalent to what `py:leads_sync` wrote (a CRM contact for the 18 the CRM didn't
know, none for the 20 it did, and the Leads row for each), at 100% coverage:

```sh
optum replay prepare --model model.json --recordings testco/recordings --deployment testco/deployment.json \
  --target py:leads_sync -o leads-mirror.json
optum replay run --service testco/generated/leads --mirror leads-mirror.json
```

Checked on a hand-made fixture by the `testco_plan_cases` ctest (and `plan cases:` unit tests):
form responses chosen over the model's orders, the branch, a normalised email, spreadsheet rows as
cases; the generated service polls and replays 5 of 5; without its branch it is caught on the two
people the CRM knew.

On the test company's recordings: the generated orders service replays **25 of 25** orders the n8n
flow handled as equivalent (the same three writes, in order, with the same values), at 100%
coverage; the generated webhook **33 of 33**. A one-word change to the generated code (`out_invoice`
to `out_refund`) makes all 25 differ, each naming the field. This closes the gap the live run left:
the generated orders service couldn't be shadowed beside the owned one, but it can be replayed
against every recorded order.

Equivalent means the candidate made the old component's writes from the same starting state and
event; it says nothing about orders not covered, or inputs never recorded (seasonal flows:
docs/plans/dormant-scope.md).

## What it costs (`optum cost`)

Stage 1's business case, from what the generated replacements were measured using and the inputs no
measurement gives:

```sh
python3 testco/measure_costs.py --orders 8          # CPU and memory per service during a business day,
                                                     # database sizes, a compressed backup's size
optum cost --measurements testco/costs/measurements.json --inputs testco/costs/inputs.json
```

`inputs.json` holds host prices (an *estimate*), the test company's bills (*illustrative*: made up),
and what only the company can set (*assumption*: staff hours and rate, the cost of downtime, its
volume). Every line of the case shows its basis, and the case says how firm it is.

On the first measurement (8 orders): the generated services use about 0.03 vCPU and 60 MB between
them, so running them costs the smallest host's floor (2.00 a month as this stage's share); storage
and backups are pennies. The case turns on people: half an hour a month of upkeep and a quarter of
securing outweigh a 25-a-month subscription on their own (**keep**), until the old way's staff time
is counted (an hour a month running the nightly script by hand, which the model found is started by
a person): then owning costs 44% less, break-even after 5.6 months (**replace**), and it flips back
if upkeep passes 0.9 hours a month. Both answers rest on assumptions a real company would set; the
report says so.

Stage 2's case counts sign-ups, not orders (`"volume": {"case": "sign-up", "cases_per_month": N}`):

```sh
python3 testco/measure_costs.py --stage 2 --orders 0 --signups 30 -o testco/costs/stage2-measurements.json
optum cost --measurements testco/costs/stage2-measurements.json --inputs testco/costs/stage2-inputs.json
```

Measured over 30 sign-ups: the lists service uses about 0.03 vCPU and 32 MB, its database 9 MB. The
spreadsheet cancels nothing (it comes with the office suite kept for email: counted as 0); the forms
tool is a made-up 25 a month, and an hour a month of staff tidying the sheet is an assumption. With
those, owning costs 33 a month against 65 (49% less), break-even after 5 months (**replace**); it
flips if upkeep passes about an hour a month, or if the old side really costs under 42.

## One service per capability

Plans can be made for a **capability** instead of a component: `optum plan-service --capability
"orders lifecycle"` plans everything the business does for an order across the components that do
it (the payment webhook, the n8n flow and the nightly script) as one service. Steps are named by
what they do, so orders invoiced by the n8n flow and by the nightly script land on the same path;
the plan describes the work, not which old script did it.

The orders-lifecycle plan (36 orders of evidence, 26 on the main path): mark the order paid (with
the event's charge id), check for an invoice, find the customer, create the invoice, post it,
complete the order, from a pending order. Its other paths are questions, each answered with a
decision in `testco/stages/lifecycle-answers.json` (and in the generated code's header).

Generated into `testco/generated/lifecycle` and **replayed: 26 of 26 orders equivalent** to what the
three old components did between them, at full coverage. **Live** (`generated-lifecycle`, the
generated pair and the owned service in shadow): a business day with every check green, 131 orders
each with one posted invoice, no write the old glue never made and the same invoice fields.
