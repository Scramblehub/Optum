# Plan: the generator, and the store of functions it copies from

*Draft of 2026-11-21, for review before anything is built. Builds on [phase3.md](phase3.md)
(the stages, the platform standards), [capabilities.md](capabilities.md) (operations, data,
workflows, capabilities, replaceability, the evidence model) and the first platform slice.*

Stage 1's owned service was written by hand from what Optum had learned. The generator writes it
instead: from the learned spec, the model and the platform standards, a service that does what the
old glue did, proved by the same gates. It is the step from *understanding* a company's software to
*building* its replacement, and the one where a mistake does the most harm, so it is designed to be
careful before it is clever.

## Principles

1. **Nothing invented.** Every decision in generated code traces to evidence (a recorded operation,
   a value seen flowing from one record to another, a workflow step, a platform standard) or to an
   **explicit assumption** that a person must confirm before the code runs. A gap becomes a question
   in the plan, never a guess in the code.
2. **Copy proven code; don't write new logic.** Behaviour that already exists and works (a company's
   own helper, a function from an earlier generated service, the platform) is copied from the
   [function store](#the-function-store) with its provenance. The generator composes; it doesn't
   compute business rules. Tax and other regulated logic is only ever copied, with its tests, never
   synthesised.
3. **A plan first, then code.** The generator first writes a *service plan* (JSON and a page for
   people): the trigger, the steps, each field's source and evidence, the assumptions and the
   questions. A person reviews the plan; code is emitted from the approved plan alone.
4. **Deterministic.** The same plan and store give byte-identical code, so regenerating shows
   exactly what changed and why.
5. **Proved, not trusted.** Generated code goes through every gate the hand-written service did:
   the contract check, shadow and reconcile, the platform drills, a live business day, plus replay
   of recorded inputs once the what-if layer exists. Passing tests is not equivalence: the gates
   report their coverage.
6. **People stay in charge.** Generated code arrives as a pull request with its plan; it never
   deploys itself; switching to it needs the stage's approvals.

## The pipeline

| Step | What | From | Output |
|---|---|---|---|
| 1. Choose what to replace | a component or capability the model classes as replaceable, and its implementations | `optum model` | the target: "billing + completing orders, as done by n8n:orders-to-accounting" |
| 2. The trigger | what starts the work: the event or schedule before the first step in the workflow | workflows (the step before), the deployment | "a payment event (charge succeeded) for an order" |
| 3. The steps | the target's operations in the order the dominant workflow path has them, each a call to a kept system | workflows, specs | "set order processing → create invoice → post it → set order completed" |
| 4. Where each value comes from | for every field each step sends, its source: a field of an earlier record, a constant, a lookup, or unknown | **value-flow inference** (below) | `invoice.ref = "order " + order.id` (seen in 63 of 63), `line.name = order.line_items[].name` ... |
| 5. Gaps | values with no source; branches the recordings never showed; the platform standards each step needs (check first, idempotency key, audit) | steps 3-4, the platform | questions for a person, the standards applied |
| 6. Emit | code composed from store functions and small templates, on the platform; a migration; the plan beside it | the approved plan, the store | a service, `plan.json`, `plan.md` |
| 7. Prove | the gates, with coverage | the stage harness, the drills | pass or fail, per gate |

### Value-flow inference: the hard part

A spec says *which* fields a call sends; the generator needs to know *where each value comes from*.
Recordings already tie records to a case (the workflow's links), so values can be matched across a
case's records:

- **Equal values:** the invoice line's `quantity` equals the order line's `quantity` in every case
  → a copy. Pseudonymised tokens still match each other, so this works on pseudonymised recordings.
- **Templates:** `ref` is `"order 41"` when the order id is 41, in every case → `"order " + id`.
- **Constants:** `move_type` is `"out_invoice"` in every call → a constant (said as such).
- **Lookups:** `partner_id` is the result of an earlier search by the order's billing email, in the
  same case → a lookup, with the search as its source.
- **Arithmetic is not inferred.** A value that is a sum or a rate (a total, a tax) is never derived
  from patterns; it comes from the store (a copied, tested function) or it's a question.

Each mapping carries how many cases support it, and any case that contradicts it. A mapping seen in
fewer cases than a threshold, or contradicted once, is a question, not code.

### Case kinds

A case is what one unit of the work is about, and it differs by target: an order for the invoicing
flow, a sign-up form response for the leads script. The plan says which kind it used and why
(`case_choice`):

- **Named:** `--case "SYSTEM RESOURCE"` (e.g. `--case "forms records"`).
- **By evidence** (the default): of the record collections the target itself reads over HTTP, the
  one whose records' unique values (an email, a name; never the record's own id, which a later call
  using is a lookup) turn up in the target's later calls, for the most records. Only the
  collection the target read counts (one table of a tool, not every table).
- **Otherwise** the model's workflow case.

Case records are found in the shapes common APIs answer with: a record is an object with its id
under `id`, `Id` or `ID`; a row `{"id": 1, "fields": {...}}` is its fields; a list is a top-level
array or an array wrapped in an object under `list`, `records`, `data`, `items` or `results` (paging
beside it); records created in bulk pair the n-th sent with the n-th id returned. Query parameters
are values like a body's (bracketed keys such as `where[0][value]` read as the structure they
spell), and so are a request's own `x-` headers.

Calls are then tied to cases as for orders, with two guards: a value ties a call to a case only once
the case existed, and a number "mentioned" in text must be a word of it ("order 41"), not digits
inside a token. A copy may be **trimmed and lower-cased** (an email normalised before use): said so,
and only where some case's text needed it. Pseudonymised recordings can't show this one: the
recorder normalises emails before it tokenises them.

**Branches.** A path that is the main path without some writes, where the read before each skipped
write (on the same system) found something in every case that skipped it and nothing in every case
that made it, is one path with a decision: the write is made `only_if` that read found nothing
("create the contact only if the search finds none"). Its cases count on the main path; the branch
is still asked (a path question, answered with a decision) with its evidence.

**Polling.** With no event recorded and nothing the work follows, the trigger is a question, and
the plan says how the old component found its work (`observed_poll`: the collection it read, how
often). An answer `{"poll": ...}` makes the generated service poll that collection, claim each new
record by id, and keep a cursor that moves past a record only once it is done.

## The function store

A library of functions that are known to work, kept with their evidence so the generator (and
people) can copy them with confidence.

| Where entries come from | Example |
|---|---|
| the company's own code | `normalize_email`, `clean_address` (found twice by diagnose's duplicated-logic finding: the store keeps one canonical copy and records both sources) |
| earlier generated services | a client for the accounting tool's JSON-RPC, "find or create a customer by email" |
| the platform | claim / finish (idempotency), transaction and audit |

Each entry records:

- **the code** and its signature, language and dependencies;
- **provenance:** source repository, file and lines, content hash, and the licence (the company's own
  code is theirs; third-party code is copied only under a licence that allows it, recorded);
- **behaviour evidence:** tests, written from recorded inputs and outputs where they exist, and the
  structural fingerprint from the duplicated-logic analysis (so copies of the same function collapse
  into one entry);
- **where it's used**, so a fix to an entry can be offered to every service that copied it;
- **restrictions:** nothing with secrets; regulated logic only verbatim, with its tests.

The store is files in the repository (one folder per entry: code, tests, `entry.json`), managed by
`optum store add | list | show | verify` (C++), so it's reviewed like any code.

## Slices

| # | Slice | Proved by |
|---|---|---|
| G1 | **Value-flow inference and the service plan** (`optum plan-service`, C++): steps 1-5 for stage 1's target, with evidence and questions (done: matches the hand-written service field by field; three questions) | the plan's field sources equal the hand-written service's, field by field, on the test company; the same on pseudonymised recordings |
| G2 | **The function store** (`optum store`): harvest the company's duplicated helpers with provenance and tests from recordings; the platform's pieces (first part done: the company's duplicated pure helpers; the platform's pieces and earlier services' clients next) | `optum store verify` runs every entry's tests; a duplicate collapses to one entry |
| G3 | **Emit** a service from an approved plan, composed from the store (done: `optum generate`; on the fixture, its calls equal the old flow's recorded calls) | deterministic (generate twice: identical); the code review reads like the plan |
| G4 | **Prove it live:** swap the generated service in for the hand-written one (done: the n8n flow and the payment webhook both generated; shadow matched 5 of 5; live with every gate green, a rehearsed fallback, and live again) | the contract check, shadow and reconcile, the five platform drills, a business day: everything the hand-written service passed |

G1 comes first, and on its own it's useful: a plan that says, with evidence, what a replacement
must do is the brief a person would otherwise write by hand.

## Per capability (done, first)

A plan can cover a capability (`--capability`) instead of one component: its implementations are
planned together, steps named by what they do, so the same work done by different old components
lines up. The orders-lifecycle capability, one generated service in place of three old components,
replays 26 of 26 recorded orders equivalent and ran live with every check green.

## Other case kinds (done, first)

The leads script (`py:leads_sync`, stage 2) works on sign-up form responses, not orders. Its plan
picks `forms records` by evidence, ties the CRM search, the contact and the Leads row to each
response by its email, and finds the branch (a contact only when the search finds none). Generated
as a polling service (`testco/generated/leads`) and **replayed: 38 of 38 responses equivalent** at
full coverage.

## Decisions

- **Languages: many, eventually, by the client's preference.** The service plan is language-neutral
  (steps, sources, standards; no code), so one plan can be emitted in any language that has an
  emitter, a platform port and store entries. Python first (the platform and the hand-written
  service are Python); further languages each add an emitter and a platform port, proved by the
  same drills and gates.
- **Plan approval: two people,** the same rule as stage switches.
- **Third-party code in the store: allowed under permissive licences** (recorded with the entry),
  **but bespoke in-house code is preferred:** when the store has both for the same job, the
  generator picks the company's own or Optum's, and a third-party entry is used only where there's
  no in-house one.
