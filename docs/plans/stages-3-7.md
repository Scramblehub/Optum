# Plan: stages 3 to 7 of the test company

*Draft of 2026-11-21, revised the same day after an independent critique. Stages 1 and 2 are done ([testco/README.md](../../testco/README.md)); this is
the plan the v0.3 gate asks for: the later stages with their order and their checks. It follows
[phase3.md](phase3.md): the same five steps, the same approvals, the same standards.*

## What every stage repeats

Stages 1 and 2 fixed the pattern. Each later stage does the same, and moves on only when every
check is green:

1. **Stand-in and glue:** the open-source stand-in behind the recording proxy, loaded from
   `generate.py`'s data, and the company's glue around it, written as the company would write it.
2. **Learned, not read:** `optum infer` on the recordings (never the stand-in's source); `optum
   model` for what the glue does and what could go; `optum plan-service` for what a replacement
   must do, with its questions answered by a person.
3. **Built:** generated where the plan is complete (`optum generate`), by hand from the spec where
   it isn't yet, on the platform standards (transactions, idempotency, audit, migrations, backups).
4. **Moved by identity:** the tool's records imported through `optum link`: identity keys only,
   precision against the ground truth ≥ 99% (at a real company: a sampled review, as
   [services-for-teams.md](services-for-teams.md) says), recall reported; records without a key stay
   in the tool's archive and are listed.
5. **The steps:** shadow, reconcile, switch, a rehearsed fallback with a day on the old tool, switch
   again, retire with the tool's data archived; a business day after each. A canary between reconcile
   and switch only where the stage allows one (table below). Approvals by the one rule in
   [services-for-teams.md](services-for-teams.md): two people when a step changes who writes
   regulated records or where personal data is kept, one otherwise; the test bench's automated
   approver on the test company, marked as such.
6. **Checks after every step:** the stage's own (below), plus regulated (tax documents unchanged),
   contract (no write to a kept system that the old glue never made), identity (the import's
   precision).
7. **Numbers:** `optum cost` before the stage (decision) and after (measured);
   `testco/before_after.py` for services paid for, places a customer is kept, lines of glue.

## The order, and why

Least disruptive first: tools staff never see, then tools that send things out, then the tools
staff use all day, when everything under them is proven. Each stage's checks lean on the earlier
stages (the identity import, the coexistence sync, the owned database).

| # | Stage | Stand-in | Who notices a mistake | Why here | Canary? |
|---|---|---|---|---|---|
| 3 | Email marketing | Listmonk (+ Mailpit as the mail server) | customers (a wrong email), regulators (consent) | sends things out but staff rarely use it; consent rules are strict and checkable | per campaign, not per person (a person on both sides could get two) |
| 4 | Scheduling | Cal.com (+ Radicale as the staff calendars, CalDAV) | customers (a missed fitting) | small, self-contained, customer-facing; time is the hard part | no: availability is shared between both sides |
| 5 | Help desk | Zammad | staff all day, customers waiting | first all-day staff tool: the staff-steps list matters most from here | no: replies to old tickets arrive by email, and a thread can't be routed by its sender |
| 6 | CRM | EspoCRM (running now) | sales all day | holds most people today: replace it once every other tool links through the identity registry | no: contacts are edited by several teams |
| 7 | Shop | WooCommerce (running now) | everyone: it's the revenue | last: checkout, payments contract and tax invoices all ride on it | yes, for new orders (an order lives on one side); refunds go to the order's side |

The canary column is a first reading. The core works out eligibility from the recorded edit paths
and references ([services-for-teams.md](services-for-teams.md)), and the plan for each stage uses that.

## Stage 3: email marketing

**Replaces:** the list, sign-ups and unsubscribes, campaigns. **Keeps (proposed):** the sending
itself, behind an adapter to an email provider: deliverability is a sender's reputation, a network
rather than software, and can't be learned from examples ([phase3.md](phase3.md), "what can't be
learned says what to keep"). The replay must show this: what the spec explains, and what it can't.

**Glue to plant:** a script copying new customers into the list (overlapping the leads glue from
stage 2: the same people, a third copy), and a campaign sent weekly.

**Consent is kept per address, never inherited.** An address receives campaigns only if that address
consented. A consent given on one address never covers another linked to the same person. An
unsubscribe on one address reaches the person's other linked addresses only if the company chooses
that, for every person alike. Consent records (when, how, the wording shown) are treated like
regulated records: never rewritten, never merged.

**Old links keep working forever.** Every unsubscribe and list-unsubscribe link in an email already
sent points at the old tool. Those URLs are a contract the owned service serves, or redirects, after
retire, for as long as old emails can be clicked.

**Checks:**
- **consent:** no campaign goes to any address after that address's unsubscribe time (to the
  second, not "the same day"); no address without its own consent record receives one.
- **old links:** after retire, every historical unsubscribe URL from the recordings is replayed and
  each one unsubscribes its address.
- **recipients:** each campaign goes to exactly the consenting addresses, once per address.
- **bounces:** a bounced address is suppressed, as the old tool did (learned from the recordings).

**Traps to plant:** one person subscribed under two emails, unsubscribing from one; an unsubscribe
arriving an hour before a campaign; a three-week-old email's unsubscribe link clicked after retire;
an address that bounces.

## Stage 4: scheduling

**Replaces:** booking pages, availability, reminders. **Keeps (proposed):** staff calendars where they
live (an external calendar, Radicale over CalDAV in the test company), synced. **How the replay
decides:** it replays the recorded availability questions ("which slots are free on Tuesday?") and
counts the share the owned side answers the same way. Below 99%, the availability logic stays with
the old tool, behind an adapter, and the plan says why.

**Checks:**
- **no double booking:** no two bookings for one resource overlap, before or after the switch;
- **time:** every booking at the same instant in old and new, across a clock change (a fitting booked
  in October for after the clocks go back is planted); reminders at the same offsets;
- **cancellations and reschedules:** the lifecycle learned (booked → rescheduled → cancelled or done)
  and enforced, as the mock does for orders.

**Core work it needs:** the spec learning time rules (offsets, time zones) from examples, with the
company's questionnaire for what traffic can't show (opening hours that only change in December:
[dormant-scope.md](dormant-scope.md)).

## Stage 5: help desk

**Replaces:** tickets, their states and assignment, the email channel (in through Mailpit), canned
replies. First tool staff use all day.

**Recording email, not only HTTP.** Inbound mail reaches the help desk over SMTP, which the HTTP
recording proxy doesn't see. A mail capture source is needed:
- the headers that thread a message (Message-ID, In-Reply-To, References, the subject's ticket
  number);
- bodies pseudonymised by the same rules;
- attachments as content hash, size and type, never their bytes (a passport scan or a medical letter
  mustn't land in the recordings).

The byte-for-byte attachment check runs on the live tools at migration time, not from recordings.

**Checks:**
- **every message threaded:** each inbound email lands on exactly one ticket, old and new agree;
- **lifecycle and SLAs:** the ticket state machine and its timers (first reply due, pending
  reminders) learned from the recordings and the questionnaire; no ticket's timer lost at the switch;
- **staff steps:** the screens and actions that change for each role, from recorded staff sessions
  (HAR import exists), stated before the switch and kept few;
- **attachments:** byte for byte, compared on the live tools when they move.

**Core work it needs:** UI-session recording for staff tools as a routine source (the builder's
suite then gets the navigation per role: [capabilities.md](capabilities.md) item 7); timer behaviour
in the spec.

## Stage 6: CRM

**Replaces:** contacts, accounts, notes, the sales pipeline (CRM fields; person identity belongs to
the identity registry, not to the CRM); and the glue that copies shop customers in (`crm_sync.py` and `crm_catchup.py`, overlapping: found in Phase 2). The unused *Loyalty tier*
field is not rebuilt (planted waste; the model must say so with its evidence).

**Checks:**
- **people by identity:** every contact once, the two John Smiths still two, Catherine Novak one
  person only because a phone links her two emails (the link's evidence shown);
- **one identity:** after the switch, the owned CRM and every other owned service look people up in
  the identity registry; the stage-2 lists and the stage-3 list point at the registry's id, not at
  copies;
- **pipeline:** deal stages learned and enforced; notes and activity history intact.

**What it changes in the numbers:** this is where "places a customer is kept" should fall most: the
lists, the mailing list and the contacts keep references to one identity instead of copies.

## Stage 7: shop

**Replaces:** catalogue, checkout, customer accounts, orders. **Keeps:** payments (card data stays
with the provider) and accounting (tax filing; invoices regulated).

**PCI scope is stated, not assumed away.** A checkout that embeds the provider's payment fields is
still in PCI scope: its payment page and every script on it must be inventoried and protected against
tampering (PCI DSS 4.0, 6.4.3 and 11.6.1). A full redirect to the provider's hosted page shrinks the
scope further. The plan names which one, as a decision for the company, and states the scope for its
assessor.

**Checks:**
- **money:** every order's total, tax and payment agree to the penny between old and new on
  replayed and live orders; every paid order has exactly one posted invoice (stage 1's check, now
  against the owned shop);
- **contract with the kept services:** payments and accounting see the same calls with equivalent
  payloads;
- **zero downtime:** reads switch first (the catalogue), then writes (checkout) behind the old shop's
  URL; the fallback rehearsed under live traffic;
- **payment page:** the script inventory and integrity controls (subresource integrity, a content
  security policy) in place and checked on every deploy, if the payment fields are embedded;
- **customers:** accounts and passwords: passwords can't be moved (hashes from a vendor may not be
  usable); the plan says so and asks: reset on first login, or keep sign-in at the old tool for a
  window.

**The highest-risk stage**, so it is the one where the what-if layer's company mirror
([phase3.md](phase3.md)) runs a full replayed week before shadowing starts.

## What the core still needs for these stages

| Need | For | Where |
|---|---|---|
| Plans, generation and replay for any case kind (form responses, tickets, bookings), not only orders | every stage | plan.cpp, generate.cpp, replay.cpp (under way for stage 2's leads) |
| Canary eligibility per entity, from edit paths and references | 3, 7 | the model |
| A mail capture source (headers, pseudonymised bodies, attachments as hashes) | 3, 5 | observe |
| A calendar stand-in (Radicale, CalDAV) | 4 | testco |
| Time rules in specs (offsets, time zones, timers) | 4, 5 | infer |
| Staff UI sessions as a routine source; staff steps per role | 5, 6, 7 | observe (HAR), suite |
| Consent and suppression as checkable invariants | 3 | model rules |
| The questionnaire as recorded evidence | 4, 5 | spec format |
| A mail server stand-in in the test company | 3, 5 | testco |

## Gate for stages 3 to 7

The same as v0.3's for each: all the steps green with a rehearsed fallback, the spec learned
without the stand-in's source, the replay agreeing, the cost case before and after, and before and
after numbers. After stage 7, the test company pays for exactly the services each stage decided to
keep, each with its evidence: payments and accounting certainly, and the email sender and the staff
calendars if stages 3 and 4 keep them. Each kept service is declared as a subscription in
`deployment.json`, so the before and after figures count it.
