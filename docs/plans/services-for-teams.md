# Plan: one company model, a few owned services

*Draft of 2026-11-21, revised the same day after an independent critique. For review before anything
is built. Extends [phase3.md](phase3.md) (stages) and [capabilities.md](capabilities.md) (the model)
from a small company to a large one.*

## The question

For a small company, the end state in the concept doc is **one** owned system: one data model,
one runtime, one interface ([concept §4.1](../../Optum-concept.md)). A large company shouldn't get
that. Its teams do different work, under different rules, with different people allowed to see
different data. One system for all of them is hard to use (everyone wades through everyone else's
screens) and hard to keep safe (a flaw anywhere reaches everything).

So for a large company Optum proposes **a few owned services**, each fitted to a group of teams.
There are two goals, and they pull against each other:

- **Simplification of use:** each team works in as few systems as possible, and each system shows
  it only its own work.
- **Degree of separation:** data and failures stay contained. Card data, tax records, HR files and
  each subsidiary's books sit behind boundaries that a bug, a leaked password or an outage can't
  cross.

These are joined by one rule that doesn't bend: **unification happens in the model, not in the
deployment.** There is one definition of each entity, one identity for each real record and one
contract language, however many services run. Melding SaaS tools means removing duplicate
*meaning* (two customer lists, two order lifecycles). It does not mean putting everything in one
process.

## Words, defined once

| Word | Means | Measured by |
|---|---|---|
| **Unify** | One definition per entity, one identity per real record, one owner per field | copies of each entity; records linked by identity (below: how precision is measured where there's no answer key) |
| **Meld** | Two tools doing the same capability on the same entity become one implementation | capability signatures matched ([capabilities.md](capabilities.md) item 4) |
| **Consolidate** | Fewer running services | service count |
| **Separate** | A boundary something can't cross (data, failure, access, law) | the separation degree of each boundary (below) |
| **Service** | One deployable owned system: its own code, store, credentials and audit chain, generated from its slice of the model | |
| **Boundary** | Where two services meet: a contract (events and calls), never a shared table | |

Unify is always total. Meld, consolidate and separate are decided per capability, with evidence.

**The stage steps, named once:** shadow, reconcile (phase3.md calls it "parallel"), switch,
fallback, retire; and, only where a stage allows it, **canary** between reconcile and switch
([workbench.md](workbench.md) §4).

**Approvals, one rule:** a switch, canary or retire needs **two people** when it changes who writes
regulated records or where personal data is kept, and **one** otherwise
([access-and-permissions.md](access-and-permissions.md)). Fallback never waits. On the test bench, the
automated approver stands in, in a test-bench log, marked as such.

## Degrees of separation

Separation isn't on or off. Each boundary gets a degree, chosen by its strictest requirement.
Every degree also includes the ones below it.

| Degree | What's separate | What it guarantees | What it costs |
|---|---|---|---|
| **S0 views** | Screens and roles only; one service, one store | People see only their work | Nothing beyond roles |
| **S1 modules** | Code modules and schemas, in one service | A change in one module can't touch another's tables (checked when it's generated) | Little: compile-time checks |
| **S2 services** | Processes and credentials; the database cluster is shared but each service has its own schema and user | One service's crash or bug can't write another's data | A contract per boundary, sync by events |
| **S3 stores** | Databases and backups | One store's compromise or restore leaves the others alone | Ops per store; cross-store consistency by sagas |
| **S4 environments** | Network, account and keys (e.g. a PCI zone) | Audit scope shrinks to the zone; nothing outside holds its secrets | A separate deployment and its pipeline |
| **S5 legal** | Legal entity, residency and ownership (a subsidiary, an EU-only store) | It can be sold, audited or moved on its own | A separate company model that links by identity |

**Hard floors**, from rules already in place, and never lowered by Optum:

- Regulated forms (tax, legal, medical) are at least S3, and never merged or rewritten
  ([diagnose.md](../diagnose.md)).
- Card data stays with the payment provider (the default) or sits at S4. A page that embeds the
  provider's payment fields is still in PCI scope: see stage 7 in [stages-3-7.md](stages-3-7.md).
- Subsidiaries and residency rules are S5.
- HR and employee data is at least S3, readable only by the roles the company names, and never
  linked to customer records unless the company declares a specific need.

## What Optum already knows, and what it needs

**Already in the model (`optum model`):**
- entities and which systems hold them;
- operations, with reads and writes, and who calls them;
- lifecycles;
- workflows, with cases linked across systems;
- capabilities by signature;
- replaceability classes;
- evidence with coverage, and staleness checks;
- the simplicity figures ([simplicity.md](../simplicity.md)), and record linking with `optum link`.

**Needed for this plan:**

| Input | Source | Kind |
|---|---|---|
| **Team of each actor** | An org mapping the company declares (team → pseudonymous actor tokens), **versioned with effective dates**, as in [capabilities.md §8](capabilities.md) | declared |
| **Sensitivity of each field** | Classes (card, personal, special category, tax, HR, internal), inferred from **field names and types only**, never from stored values (below), then confirmed by the company | inferred, then confirmed |
| **Atomic invariants** | Pairs of writes that must succeed or fail together, mined from the cases (below: what counts as evidence), then confirmed | inferred, then confirmed |
| **Legal entities and residency** | Declared per system and per record type | declared |
| **A recording authorisation** | Signed by the company before anything is recorded: scope (systems, teams), legal basis, how staff were told, duration | declared |

Nothing here is decided by Optum. The declared inputs are the company's. The inferred ones are
shown, with their evidence, until a person confirms them.

**Sensitive values are withheld until classified.** Today the recorder pseudonymises personal
patterns (names, emails, phones, addresses) at capture and redacts secrets. That isn't enough once HR
records, national insurance numbers, salaries or ticket bodies with health details can pass through.
So capture becomes default-deny for values: a field's value is recorded only once the field is on a
reviewed allow-list. Until then it is withheld or kept as a keyed hash (equal values still match).
Sensitivity is inferred from names and types, so classifying needs no clear values. Systems that hold
floor-class data (HR, health) are not recorded at all until the company's data protection officer
signs off.

**The key and the org mapping are fixed for an engagement.** If the company rotates its pseudonym key
mid-engagement, tokens before and after no longer match. So the key is frozen for the engagement.
When it must change, the company re-pseudonymises a crosswalk (old token to new) with both keys, on
its side. The org mapping is versioned with effective dates. A team that drops below the minimum
size mid-stage has its team figures withheld from that date, with the reason shown. They are never
shown for the smaller group.

## The boundary problem, stated exactly

**Units.** A unit is a capability instance: one capability (billing, the case lifecycle, customer
records, ...) on one entity, with its operations, the fields it writes, and its workflow steps.
Units, not teams, are what get placed: reorganisations move people, not the work.

**Placing units.** A *partition* puts every unit in exactly one service, and gives each pair of
services that talk a separation degree.

**Hard constraints.** A partition that breaks any of these is never proposed:

1. **One writer per field.** Each field of each entity is written by exactly one service. Others
   read it through the contract or a replica. A field written by anyone outside the engagement's
   scope is owned by "the existing system", and the team's service reads it.
2. **Atomic invariants inside one service, or a saga.** Two kinds of invariant:
   - **Internal**, both writes in owned services: they stay in one service, unless the company
     accepts a saga with a compensating step for that invariant.
   - **Crossing a kept system** (an invoice in the kept accounting tool for a paid order): always a
     saga with compensation, checked by reconciliation, since a kept tool can't share a transaction.

   An invariant is proposed only with a minimum support (20 cases by default) **and** evidence of its
   order or its failure: a case where one write failed and the other was undone, or never happened.
   Writes that merely happened together are not enough.
3. **Floors.** Every boundary's degree is at least the floor of the strictest data that crosses it
   or sits on either side.
4. **Kept SaaS stays outside.** Payments, accounting and filing are reached through adapters, one
   per kept tool, owned by the service whose unit calls it most.
5. **No cycles of synchronous calls between services.** Where the cases show a cycle, the reverse
   direction becomes an event.

**What's measured.** These are raw numbers, reported for each partition, with no single score:

| Measure | Definition, over the recorded (or replayed) cases |
|---|---|
| **Services** | how many |
| **Systems per team** | for each team: how many services its cases touch, median and 95th percentile |
| **Screens per case** | for each team's workflows: the services a person switches between to finish one case |
| **Boundary crossings per case** | calls and events across services per case; synchronous ones apart |
| **Blast radius** | for each service: the share of each team's cases that stop if it's down |
| **Access surface** | for each sensitive class: the actors who could read it, against those who did |
| **Sync links** | data copied across boundaries (replicas), with each one's owner and staleness |
| **Melds** | SaaS tools whose capability is absorbed, and the subscriptions retired |
| **Moves** | for a partition replacing an earlier one: the units that move, and the records migrated |

**First version: one proposed partition, checked and measured.** The proposal is one service per
legal entity, split further only where a floor requires it. Optum checks it against the hard
constraints and reports the measures. The company edits it (moves a unit, splits a service) and has
it re-checked and re-measured. Engagements start with one team, so there's rarely more to choose
between.

**Later, when a second team's engagement exists: the search.**
1. Merge the units that must stay together (internal invariants, one writer per field) with
   union-find.
2. Mark the pairs that must stay apart (floors).
3. Cluster the rest by coupling. The edge weight between units is the boundary crossings per case
   they'd cause if split, plus a team-affinity term.
4. Report the partitions on the Pareto front (services against crossings against systems per team).

Both run in the C++ core (`optum model --services`), deterministically.

**Abstention.** A unit with too little evidence isn't placed: coverage below the threshold, or
dormant scope ([dormant-scope.md](dormant-scope.md)). It is listed as "unplaced: needs a decision",
next to the nearest candidate service and why.

## Melding: when two tools become one

Two tools are melded only when all four checks pass:

1. **Same entity:** records linked by identity, never by coincidence (the Phase 3 rule).
2. **Same capability:** the same signature on both sides.
3. **Compatible lifecycles:** the union of the two state machines has no conflicts. A conflict is
   a state the teams name alike but leave by different transitions, or a transition one allows and
   the other forbids.
4. **Separation allows it:** no floor puts the two sides apart.

If check 3 fails, the teams really do work differently. There are two options, both shown with
their numbers:
- **One service with per-team policy:** the variants become rules in the model ("support may reopen
  a closed case; sales may not"). This is the default when the variants differ only in steps
  allowed.
- **Two services with a shared entity:** when the variants differ in data or law.

Workflow variants found under [capabilities.md §8](capabilities.md) feed this check directly.

## The layer that stays unified across services

Each service is generated from its slice of one company model. These pieces span all of them:

- **The identity registry owns person identity.** It holds one id per real record and the crosswalk
  to each tool's ids. No other service is the "people hub": the owned CRM (stage 6) owns CRM fields,
  not identity. There is **one registry per legal entity or residency zone**, each at its zone's floor.
  Zones are linked by an opaque cross-zone id that only the company can resolve, so an EU customer's
  ids never leave the EU registry. HR records aren't linked across domains (the floor above). Each
  service keeps only the ids and the fields it owns.
- **Contracts:** events and calls between services, generated from the model with typed clients
  (`openapi.json` and `types.ts`, per service), **versioned**, so a regeneration that changes a
  contract is a new version, not a silent break. A contract test runs for every boundary in the
  stage runner.
- **Consistency:** an outbox for events (no event without its commit, no commit without its
  event); sagas where the invariant rules above say; reconciliation reports per sync link.
- **The platform standards:** the same per service: transactions, idempotency, hash-chained audit,
  backup and restore, retention, migrations and drills ([phase3.md](phase3.md) `feat/platform`).
  Each service has its own audit chain, and the chains cross-reference at boundaries, so a case can
  be followed end to end.
- **Observation:** one case id carried across services. Cycle times and errors per case are
  measured across the whole company, not per service.
- **Interfaces per team:** each team gets a front end composed of the services its work touches
  (built in the [workbench](workbench.md), one workspace per team front end). Screens per case is
  the number to drive down.

**Precision of identity links, without an answer key.** In the test company, links are scored
against the ground truth. A real company has none. There, the company reviews a stratified sample of
links: by tool pair and key kind, 200 by default. The precision is reported with its confidence bound,
next to the conflict and abstention counts `optum link` already gives. A link kind that fails review
is switched off for that engagement.

## Rehearsing a partition before anything moves

The chosen partition is checked on a mirror, with the [what-if layer](phase3.md), before it becomes a
plan:

1. **Replay:** the recorded business days are run through the generated services of the partition.
   The outcomes are reconciled record by record against the recordings, and boundary crossings are
   counted for real, not estimated.
2. **Outage drill:** each service is stopped in turn. The cases that stop are measured against the
   blast radius predicted for it.
3. **Breach drill, on the mirror only:** the access policy comes from an export of the customer's
   identity and access setup, read-only, which they choose to give. Each service's role on the
   mirror tries to read every sensitive class; anything readable beyond its boundary's degree is a
   finding. In production, Optum never holds every service's credentials. It generates a test plan,
   and the customer runs it with their own tooling.
4. **Move drill:** one unit is moved to another service, records migrated by identity, then moved
   back. This proves a partition can be changed later: regenerate, migrate, replay. That proof is
   what makes choosing one now safe.
5. **Verdict:** confirmed, rejected (with the first difference), or not covered, each with how much
   of the partition's units the replay exercised.

## Starting with one team, not the whole company

From conversations with people in the field (2026-11-21): an engagement should start with one branch
or team's part of the business, not the whole company. A whole-company rebuild is too big to trust,
and the teams shouldn't share systems anyway: security has no business in the accounting software,
and accounting has none in security's tools.

So an engagement's scope is **one team's units**, and the rest of the company stays as it is:
- **Recording is scoped, with one exception.** Optum records the tools and glue the team's cases
  touch, and the team's actors in full, in **two layers**: the team as one, and each person in it
  (below). It also records **writes, not reads**, from every other actor
  on the entities in scope, with those actors collapsed into one token ("outside the team"). Without
  them, the one-writer rule would give the team's service a field that another team also edits. If
  the company refuses this, the plan says so: every in-scope field then stays owned by the existing
  system, read-only to the new service, until proven otherwise.
- **What gets generated:** that team's service (or two, if a floor splits them), linked to the rest of
  the company through the identity registry and contracts. Untouched tools are reached through
  adapters, as kept SaaS are.
- **Later teams join the same model:** each new engagement adds units with the existing services
  fixed. A later team never forces an earlier one to move, unless the company accepts a move that the
  move drill has proved.

**Two layers: the team, and the people in it.** Every figure about a team is kept at both levels:
the team as one, and each person in it, under their pseudonymous token.
- **Why both:** one person's habit, such as visiting one tool fifty times a day, can make a whole
  team look as if it lives in that tool. Team totals alone hide that, and so do averages. So each team
  figure is reported with its spread across people: the median person, the range, and how much of the
  total the busiest person accounts for.
- **Concentration is flagged:** when one person makes up more than half of a team's use of a tool or
  a step, the figure is marked "concentrated". The design is then checked against the median person,
  not the total. The same holds for the canary's and the Compare's numbers.
- **People stay anonymous.** The per-person layer is pseudonymous: tokens, never names, with the
  minimum group size before any team figure is shown ([capabilities.md §8](capabilities.md)). It feeds
  Optum's design decisions and the spread above. Showing the customer which person is which isn't
  offered for now. If customers ask for it, it becomes an opt-in under the rules in capabilities §8.

**Shared entities and switching: also both layers.** Ownership is tracked per team and per record.
The team layer decides the default switch. The record layer shows, for each record, who edited it and
which side owns it now, so a cross-team edit is seen where it happens. One owner per record, at every
moment:
- **Per-team switching** (one team on the new service while another is still on the old tool) is
  allowed only for entities no other team edits.
- **Canary routing** is allowed only for entities where a case stays on one side for its whole life.

Optum works out which entities qualify, from the recorded edit paths and references, and the plan
lists them. For the rest, the stage switches all of that entity's teams together. A per-record
owner, with the old tool made read-only for records the new side owns, is the alternative, and only
where the old tool can actually be made read-only per record.

## Overviews: management, and IT and security

Each team's service is simple because it shows only that team's work. Two groups need to see across
the services. Both get read-only views that span the services, served behind the customer's identity
provider (below), with access per view decided by the customer and logged in the audit chain.

**Management** gets raw numbers per team and per flow, with no scores or rankings of people (the
rules of [capabilities.md §8](capabilities.md), with the minimum group size applied per step as well
as per team, so a step with one approver never shows that person's waits):
- cases, cycle times and where cases wait;
- error rates;
- cost per month, against the SaaS it replaced;
- before and after for each stage: services paid for, places a customer is kept, lines of glue;
- the stages under way, and their checks.

**IT and security** see the boundaries and what crosses them:
- every service with its separation degree and owner;
- the access surface for each sensitive class (who could read it, against who did);
- the audit chains, and whether each verifies;
- the drills' last results;
- sync links and their staleness;
- kept SaaS and their adapters;
- anything that breaks a floor, flagged;
- the differences between the access policy Optum proposed and what the customer applied.

Neither view can change data in the team services. Changes go through the services and their
approvals.

## Hooks and monitors in every service

A view isn't enough for IT and security: they need access and tools for each system they look after.
Every generated service comes with hooks built in, in the same commit as the service. What is done
with them is the customer's.

**What each service emits** (the platform standards' "knowing it works", made concrete):

*Built (2026-12-02), in every service `optum generate` writes, Python and JavaScript: `GET /health`;
`GET /ready` (the platform's store and each kept system's address checked, 503 naming what isn't
ready); `GET /metrics` (Prometheus text: cases by outcome, calls, errors and seconds per kept system and
operation); structured JSON log lines with ids and timings, never a record's values; security events
for unknown paths and malformed events. `optum gate` checks they're present. Still to build: time per
plan step, sync staleness, sign-in and sensitive-class events (with sign-in), the proposed monitors,
OpenTelemetry export.*

| Hook | What | Generated from |
|---|---|---|
| health | liveness and readiness, with each dependency checked (its store, the kept systems it calls) | the plan's dependencies |
| metrics | cases, time per step, errors per operation, queue and claim backlogs, sync staleness per link | the plan's steps; the sync links |
| logs | structured, one line per step with the case id carried across services; personal values pseudonymised as in the recordings | the platform |
| security events | sign-ins, permission denials, access to each sensitive class (who read what, when), admin actions, approvals used, unusual volume | the sensitivity classes; the roles |
| audit export | the hash-chained audit, streamable, with its head published elsewhere so it can't be quietly rewritten | the platform's audit |

**Proposed monitors**, each named with the evidence for its threshold:

*Built (2026-12-02): `optum monitors --service S... --specs DIR` (`-f prometheus` writes a rules file):
errors per kept system at twice the recorded rate (at least 1%), slowness at the recorded p95 (infer
now keeps each operation's durations), failing cases, stuck claims, the /ready probe, the audit chain
and each system's request contract as scheduled checks. Still to add: a step slower than its measured
time (needs per-step metrics), sync staleness, sensitive-class reads; and the drill that proves each
fires.*
- an error rate above what the recordings showed;
- a step slower than its measured time;
- a sync link staler than its contract;
- a claim stuck past its lease;
- an audit chain that doesn't verify;
- a sensitive class read by someone outside the roles that did so before;
- a kept system answering in a shape its contract doesn't have.

On the test bench, a drill proves each one fires.

**Into the tools IT and security already use:** metrics and traces through OpenTelemetry, security
events to their SIEM (syslog or OTLP), alerts to their pager or chat. These are adapters for them to
point where they choose, not a console of Optum's.

**Who decides security: the customer, never Optum.** Optum doesn't create users, grant permissions,
or install and configure security tooling. A program that sets up access by itself is dangerous (it
holds the keys it hands out) and fragile (it breaks when the company's identity setup changes).

| Optum | The customer (their IT and security) |
|---|---|
| generates the hooks: the events, metrics and logs a monitor or SIEM can use | decides which tools receive them, and wires them up |
| integrates with what the customer runs: their identity provider for sign-in (OIDC or SAML), their groups, their monitoring, their deployment pipeline | owns those systems; Optum gets only what they grant |
| **proposes** an access policy per service (roles observed in the old tool, least privilege, operate apart from investigate, no cross-reach) as reviewable config, with the evidence for each line | reviews, changes and applies it, in their tools, by their process |
| proposes monitors and thresholds, with their evidence | chooses which to run, sets thresholds, owns the alerts |
| checks, read-only, how what runs differs from what it proposed, and shows the difference | decides what to do about it: a difference is expected, not drift to undo |

A generated service starts with no access beyond what the customer's identity provider and policy
grant. Emergency access (break-glass) and who approves it are the customer's procedure; Optum logs
its use in the audit chain.

**Optum's own suite and console follow the same rule.** `optum serve`'s local users (`optum users
add`) are for the demo and the test bench only. At a customer, it signs people in through their
identity provider and maps their groups to its viewer and admin roles. It keeps no local accounts,
so MFA and leavers are handled where they already are.

## A demo company for prospective customers

The test company becomes the demo: a made-up business, run end to end, to show a prospect what an
engagement looks like:
1. its sprawl;
2. Optum learning it;
3. one team's stage through the steps;
4. the team's new service;
5. the overviews;
6. the before and after numbers.

The rules:
- **Every number carries its basis:** measured, replayed, assumption or illustrative. The stage 1
  speed-up (0.25 s against 96 s) partly reflects the test company's own 5-minute polling, and its
  cost case rests on made-up bills. The demo says both.
- **Generic roles:** the tools are shown by role ("payments", "accounting", "the CRM"), not as stand-ins
  for named vendors. There's no real company's name, branding or likeness, and the data uses `example.*`
  domains only.
- **No fixed credentials:** each demo instance is set up with fresh accounts, never the test
  company's fixed ones.

It is served by `optum serve` as a scripted run a prospect can watch or click through.

## Rolling out across teams

Each service follows the stage steps. Across services:

- **Order:** the identity registry first, in shadow, since everything links through it. Then least
  shared first.
- **Per-team switching** only for qualifying entities (above).
- **The old SaaS stays in sync** until every team that used it has switched. A meld retires a
  subscription only after its last team.
- **Each team's switch states, in advance,** the staff steps that change for that team. A team's
  switch has its own rollback, rehearsed.

The test company's stages 3 to 7 are ordered by tool ([stages-3-7.md](stages-3-7.md)), because it has
one team today. Once `feat/testco-teams` adds teams, later stages are grouped per team, and the demo
stages whichever team's tools are done.

## The test company, grown to test this

The retailer in `testco/` has one team's worth of work. To test boundaries it needs an answer key
for them. That means the same stand-ins, plus:

| Added | Why |
|---|---|
| **Teams:** sales, support, warehouse, finance, HR, with declared actor tokens and a versioned org mapping (one move between teams mid-run) | Systems per team and screens per case are measurable; the org change is handled |
| **A second legal entity** (an EU subsidiary with its own accounting stand-in and an EU-only customer store) | An S5 boundary and residency, with two registries linked by an opaque id |
| **HR records** (a small employee store, special-category fields), recorded only with a stand-in sign-off | An S3 floor no meld may cross; the default-deny capture tested |
| **Card data kept at stripe-mock** | The payments floor holds; nothing caches a card |
| **Planted traps** | listed below, each with its expected result per partition |

| Trap | Expected |
|---|---|
| Two teams writing the same field | flagged as a cross-team write in every partition; a constraint violation only in partitions that put those teams in different services |
| A synchronous call cycle | flagged; the reverse direction proposed as an event |
| The same "closed" state left differently by support and sales | a lifecycle conflict; per-team policy proposed |
| A spreadsheet both finance and the EU subsidiary edit | a residency breach |
| A unit seen only in December | abstains |
| Two writes that happen together but aren't atomic (no failure or order evidence) | not proposed as an invariant |

**The answer key** is written before anything runs. The test checks the hard constraints first (no
false negatives allowed), then the traps, then whether the proposed partition, or one a person judges
reasonable, passes the checks and drills.

## Branches, in order

| # | Branch | Job | Size |
|---|---|---|---|
| 1 | `feat/capture-default-deny` | Value capture by allow-list (withheld or keyed hash otherwise); the recording authorisation checked before recording starts | 1 week |
| 2 | `feat/testco-teams` | The added teams, subsidiary, HR store and traps; the versioned org mapping; the answer key | 1–2 weeks |
| 3 | `feat/model-sensitivity` | Field sensitivity classes from names and types, with evidence and confirmation; the floors | 1 week |
| 4 | `feat/model-invariants` | Invariants with support and order or failure evidence, internal or crossing a kept system; one-writer-per-field with outside writers; synchronous cycle detection | 1–2 weeks |
| 5 | `feat/model-services` | Units, the hard constraints, the measures, the proposed partition and editing it, abstention, canary and per-team eligibility per entity: `optum model --services` | 2 weeks |
| 6 | `feat/identity-registry` | Registries per zone, federated; crosswalk, ownership, reconciliation; sampled precision review | 1–2 weeks |
| 7 | `feat/generate-partition` | Generate a partition's services: per-service stores, versioned contracts, outbox, typed clients, per-service audit chains | 2–3 weeks |
| 8 | `feat/partition-drills` | Replay, outage, breach (mirror, customer-exported policy) and move drills, with verdicts and coverage | 1–2 weeks |
| 9 | `feat/service-ops` | Hooks in every generated service; OIDC/SAML and monitoring integration; proposed policies and monitors as reviewable config; the read-only difference check | with 7 |
| 10 | `feat/overviews` | The management and IT/security overviews, read-only, behind the customer's identity provider | with 7 |
| 11 | `feat/serve-sso` | `optum serve` signing in through the customer's identity provider; local users for demo and test bench only | with 10 |
| 12 | `feat/meld-check` | The four-check meld test, lifecycle conflict detection, per-team policy | 1 week |
| 13 | `feat/demo-company` | The grown test company as a scripted, clickable demo, every number with its basis | after 8 |
| 14 | `feat/model-search` | The Pareto search across partitions | when a second team's engagement exists |

**Gate:**
- On the grown test company, every hard constraint in the answer key is found and every trap gives
  its expected result.
- The proposed partition (or the one a person edits it into) passes all four drills.
- One team switches to its services through all the steps, with a rehearsed rollback.
- Before and after numbers are reported per team: systems per team, screens per case, copies of each
  entity, access surface, and subscriptions.

## Risks

| Risk | What to do |
|---|---|
| **Conway's law in reverse:** boundaries copy today's org chart, flaws and all | Units are capabilities, not teams; a reorganisation is replayed as a what-if to show which boundaries it would move |
| **A distributed monolith:** services so coupled that every case crosses every boundary | Crossings per case reported, synchronous ones apart; one service per legal entity is the default |
| **Splitting too early** | Splits beyond the floors need a measured gain in systems per team or blast radius |
| **Inferred sensitivity or invariants are wrong** | Nothing inferred is used until a person confirms it; invariants need failure or order evidence, not co-occurrence |
| **Recording exposes what it shouldn't** | Default-deny capture; floor-class systems not recorded without sign-off; a signed authorisation first |
| **Team analysis singles out people** | Minimum group sizes per team and per step, pseudonymous actors, raw numbers only; the per-person layer is for spread and design, not shown to the customer |
| **One person's habit skews a team's figures** | Every team figure with its spread across people; concentration flagged; designs checked against the median person |
| **Cross-service consistency bugs** | The outbox by default, sagas only where the invariant rules say, daily reconciliation per sync link, the replay drill before any switch |
| **The model drifts as the company changes** | Staleness checks exist already; the org mapping is versioned; a partition records the inputs it rests on and is re-measured when they change |

## Decisions for you

- **Decided 2026-11-22:**
  - **Recording:** two layers, the team as one and each person in it, pseudonymous. Writes from
    outside the team on in-scope entities are recorded too, under one "outside the team" token.
  - **Shared entities:** ownership is tracked per team and per record.
  - **People:** anonymous to the customer for now.
- **Person identity:** owned by the registry, one per zone (proposed); the CRM owns only CRM fields.
- **The grown test company's shape:** the five teams, the EU subsidiary and the HR store, or a
  business type the interviews point to.
- **The first team for the demo** (proposed: customer care; it touches personal data but not money or
  tax).
- **Thresholds:** invariant support (20 cases), the sampled-review size (200 links), the minimum group
  size (5, as in capabilities.md).
