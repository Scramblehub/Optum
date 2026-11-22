# Plan: one company model, a few owned services

*Draft of 2026-11-21, for review before anything is built. Extends [phase3.md](phase3.md) (stages)
and [capabilities.md](capabilities.md) (the model) from a small company to a large one.*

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
| **Unify** | One definition per entity, one identity per real record, one owner per field | copies of each entity; records linked by identity (precision ≥ 99%, recall reported) |
| **Meld** | Two tools doing the same capability on the same entity become one implementation | capability signatures matched ([capabilities.md](capabilities.md) item 4) |
| **Consolidate** | Fewer running services | service count |
| **Separate** | A boundary something can't cross (data, failure, access, law) | the separation degree of each boundary (below) |
| **Service** | One deployable owned system: its own code, store, credentials and audit chain, generated from its slice of the model | |
| **Boundary** | Where two services meet: a contract (events and calls), never a shared table | |

Unify is always total. Meld, consolidate and separate are decided per capability, with evidence.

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
- Card data is at least S4, or stays with the payment provider (the default: payments are kept
  SaaS).
- Subsidiaries and residency rules are S5.
- HR and employee data is at least S3, readable only by the roles the company names.

## What Optum already knows, and what it needs

**Already in the model (`optum model`):**
- entities and which systems hold them;
- operations, with reads and writes, and who calls them;
- lifecycles;
- workflows, with cases linked across systems;
- capabilities by signature;
- replaceability classes;
- evidence with coverage, and staleness checks.

**Needed for this plan:**

| Input | Source | Kind |
|---|---|---|
| **Team of each actor** | An org mapping the company declares (team → pseudonymous actor tokens), as in [capabilities.md §8](capabilities.md) | declared |
| **Sensitivity of each field** | Classes (card, personal, special category, tax, HR, internal): rules over field names, types and values, which the company then confirms | inferred, then confirmed |
| **Atomic invariants** | Pairs of writes that must succeed or fail together ("an invoice exists only for a paid order"), mined from the cases and confirmed | inferred, then confirmed |
| **Legal entities and residency** | Declared per system and per record type | declared |
| **Availability need per capability** | Declared, or from how cases fail now | declared |
| **Change rate per capability** | The history of the company's own code and config (git, n8n versions) | observed |

Nothing here is decided by Optum. The declared inputs are the company's. The inferred ones are
shown, with their evidence, until a person confirms them.

## The boundary problem, stated exactly

**Units.** A unit is a capability instance: one capability (billing, the case lifecycle, customer
records, ...) on one entity, with its operations, the fields it writes, and its workflow steps.
Units, not teams, are what get placed: reorganisations move people, not the work.

**Placing units.** A *partition* puts every unit in exactly one service, and gives each pair of
services that talk a separation degree.

**Hard constraints.** A partition that breaks any of these is never proposed:

1. **One writer per field.** Each field of each entity is written by exactly one service. Others
   read it through the contract or a replica.
2. **Atomic invariants stay inside one service.** Two writes that must commit together are in the
   same service. Or, if the company accepts it explicitly for that invariant, they become a saga
   with a compensating step, listed as such.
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

**Search.**
1. Merge the units that must stay together (atomic invariants and one writer per field) with
   union-find.
2. Mark the pairs that must stay apart (floors).
3. Cluster the rest by coupling. The edge weight between units is the boundary crossings per case
   they'd cause if split, plus a team-affinity term: units used by the same teams pull together.
4. For each service count, from the smallest feasible to "one per team", keep the best partition
   for each trade-off.
5. Report the partitions on the Pareto front (services against crossings against systems per
   team), usually three to six.

The search is deterministic and runs in the C++ core (`optum model --services`). The company
picks from the front, or edits a partition and has it re-measured.

**Abstention.** A unit with too little evidence isn't placed by the search. That means coverage
below the threshold, or dormant scope ([dormant-scope.md](dormant-scope.md)). It is listed as
"unplaced: needs a decision", next to the nearest candidate service and why.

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

- **The identity registry:** one id per real record and the crosswalk to each tool's ids (the
  record matching, as a service of its own at S2). Each service keeps only the ids and the fields
  it owns.
- **Contracts:** events and calls between services, generated from the model with typed clients
  (the builder's suite's `openapi.json` and `types.ts`, per service). A contract test runs for
  every boundary in the stage runner.
- **Consistency:** an outbox for events (no event without its commit, no commit without its
  event); sagas only where a confirmed invariant allows one; reconciliation reports per sync link.
- **The platform standards:** the same per service: transactions, idempotency, hash-chained audit,
  backup and restore, retention, migrations and drills ([phase3.md](phase3.md) `feat/platform`).
  Each service has its own audit chain, and the chains cross-reference at boundaries, so a case can
  be followed end to end.
- **Observation:** one case id carried across services. Cycle times and errors per case are
  measured across the whole company, not per service.
- **Interfaces per team:** each team gets a front end composed of the services its work touches
  (the separately built UI, per the [frontend split](builders-suite.md)). Screens per case is the
  number to drive down. One team may use one front end over three services.

## Rehearsing a partition before anything moves

Every proposed partition is checked on a mirror, with the [what-if layer](phase3.md), before it
becomes a plan:

1. **Replay:** the recorded business days are run through the generated services of the
   partition. The outcomes are reconciled record by record against the recordings, and boundary
   crossings are counted for real, not estimated.
2. **Outage drill:** each service is stopped in turn. The cases that stop are measured against the
   blast radius predicted for it.
3. **Breach drill:** each service's credentials are used to try to read every sensitive class.
   Anything readable beyond the boundary's degree fails the partition.
4. **Move drill:** one unit is moved to another service, records migrated by identity, then moved
   back. This proves a partition can be changed later: regenerate, migrate, replay. That proof is
   what makes choosing one now safe.
5. **Verdict:** confirmed, rejected (with the first difference), or not covered, each with how much
   of the partition's units the replay exercised.

## Starting with one team, not the whole company

From conversations with people in the field (2026-11-22): an engagement should start with one branch
or team's part of the business, not the whole company. A whole-company rebuild is too big to trust,
and the teams shouldn't share systems anyway: security has no business in the accounting software,
and accounting has none in security's tools.

So an engagement's scope is **one team's units**, and the rest of the company stays as it is:
- **Recording is scoped too:** only the tools and glue that team's cases touch, and only the actors the
  org mapping puts in that team. Nothing else is recorded or analysed, which also keeps the access
  Optum needs small ([access-and-permissions.md](access-and-permissions.md)).
- **What gets generated:** that team's service (or two, if a floor splits them), linked to the rest of
  the company through the identity registry and contracts. Untouched tools are reached through
  adapters, as kept SaaS are.
- **Later teams join the same model:** each new engagement adds units and re-runs the search with the
  existing services fixed. A later team never forces an earlier one to move, unless the company
  accepts a move that the move drill has proved.

The search above works unchanged on a scope: the units outside it are pinned to "existing system".

## Overviews: management, and IT and security

Each team's service is simple because it shows only that team's work. Two groups need to see across
the services. Both get read-only views that span the services, with access granted per view and
logged in the audit chain.

**Management** gets raw numbers per team and per flow, with no scores or rankings of people (the
rules of [capabilities.md §8](capabilities.md)):
- cases, cycle times and where cases wait;
- error rates;
- cost per month, against the SaaS it replaced;
- before and after for each stage: services paid for, places a customer is kept, lines of glue;
- the stages under way, and their checks.

**IT and security** see the boundaries and what crosses them:
- every service with its separation degree, credentials and owner;
- the access surface for each sensitive class (who could read it, against who did);
- the audit chains, and whether each verifies;
- the drills' last results: restore, outage, breach, move;
- sync links and their staleness;
- kept SaaS and their adapters;
- anything that breaks a floor, flagged.

These overviews are generated with the services, from the same model, so they can't drift from
what runs. Neither view can change data in the team services. Changes go through the services and
their approvals.

## Hooks and monitors in every service

A view isn't enough for IT and security: they need access, permissions and tools for each system
they look after. So every generated service comes with its monitoring and its operational access
built in, generated from the same model, in the same commit as the service, and tested by the
same drills. Nothing is added by hand afterwards, so nothing drifts.

**What each service emits** (the platform standards' "knowing it works", made concrete):

| Hook | What | Generated from |
|---|---|---|
| health | liveness and readiness, with each dependency checked (its store, the kept systems it calls) | the plan's dependencies |
| metrics | cases, time per step, errors per operation, queue and claim backlogs, sync staleness per link | the plan's steps; the sync links |
| logs | structured, one line per step with the case id carried across services; personal values pseudonymised as in the recordings | the platform |
| security events | sign-ins, permission denials, access to each sensitive class (who read what, when), admin actions, approvals used, unusual volume | the sensitivity classes; the roles |
| audit export | the hash-chained audit, streamable, with its head published elsewhere so it can't be quietly rewritten | the platform's audit |

**Monitors** are generated per service from what is known about it, not from generic templates:
- an error rate above what the recordings showed;
- a step slower than its measured time;
- a sync link staler than its contract;
- a claim stuck past its lease;
- an audit chain that doesn't verify;
- a sensitive class read by someone outside the roles that did so before;
- a kept system answering in a shape its contract doesn't have.

Each monitor names the evidence its threshold came from, and the company can change it. A drill
proves each one fires: break the sync, see the alert, as the platform drills do today.

**Into the tools IT and security already use.** Adapters, not a new console to learn:
- metrics and traces through OpenTelemetry (so Prometheus, Grafana or Datadog);
- security events to their SIEM (syslog or OTLP);
- alerts to their pager or chat.

The overview is where it comes together, not the only place it lives.

**Who decides security: the customer, never Optum.** Optum doesn't create users, grant
permissions, or install and configure security tooling on its own. A program that sets up access by
itself is dangerous (it holds the keys it hands out) and fragile (it breaks when the company's
identity setup or policies change). The split:

| Optum | The customer (their IT and security) |
|---|---|
| generates the service's hooks: the events, metrics and logs a monitor or SIEM can use | decides which tools receive them, and wires them up |
| integrates with what the customer already runs: their identity provider for sign-in (SSO), their roles and groups, their monitoring, their deployment pipeline | owns those systems; Optum gets only what they grant |
| **proposes** an access policy per service (roles from those observed in the old tool, least privilege, operate apart from investigate, no cross-reach), as reviewable config with the evidence for each line | reviews, changes and applies it, in their own tools, by their own process |
| proposes monitors and thresholds, each with its evidence | chooses which to run, sets the thresholds, owns the alerts |
| shows in the console what is configured and what it sees: who could read each sensitive class, the gaps between the proposal and what was applied | controls the console's own access too |
| checks, read-only, that what runs matches what the customer applied, and says where it doesn't | decides what to do about a difference |

So a generated service starts with no access at all, apart from what the customer's identity
provider and policy grant it. The breach drill tests the policy the customer applied, not one
Optum invented. Emergency access (break-glass) and who approves it are the customer's procedure;
Optum logs its use in the audit chain.

## A demo company for prospective customers

The test company becomes the demo: a made-up business, run end to end, to show a prospect what an
engagement looks like:
1. its sprawl;
2. Optum learning it;
3. one team's stage through the five steps;
4. the team's new service;
5. the overviews;
6. the before and after numbers.

The demo is generated (`demo/` today holds a recorded slice; it grows into a scripted run that a
prospect can watch or click through in the suite, served by `optum serve`). It uses only made-up
data and no real company's name or branding.

## Rolling out across teams

Each service follows the [five stage steps](phase3.md) (shadow, parallel, switch, fallback,
retire). Across services:

- **Order:** least shared first. A service used by one team, with few boundaries, goes before the
  identity registry's busiest consumers. The identity registry itself goes first, in shadow, since
  everything else links through it.
- **One team switches at a time,** even within one service, behind its per-team front end.
- **The old SaaS stays in sync** until every team that used it has switched. A meld retires a
  subscription only after its last team.
- **Each team's switch states, in advance,** the staff steps that change for that team. A team's
  switch has its own rollback, rehearsed.

## The test company, grown to test this

The retailer in `testco/` has one team's worth of work. To test boundaries it needs an answer key
for them. That means the same stand-ins, plus:

| Added | Why |
|---|---|
| **Teams:** sales, support, warehouse, finance, HR, with declared actor tokens | Systems per team and screens per case are measurable |
| **A second legal entity** (an EU subsidiary with its own accounting stand-in and an EU-only customer store) | An S5 boundary and residency, with records that must link across it but never move |
| **HR records** (a small employee store, special-category fields) | An S3 floor that no meld may cross |
| **Card data kept at stripe-mock** | Confirms the payments floor holds and that nothing caches a card |
| **Planted traps** | Two teams writing the same field (the one-writer rule must flag it); a synchronous cycle (must become an event); the same "closed" state left differently by support and sales (a lifecycle conflict); a shared spreadsheet that both finance and the EU subsidiary edit (a residency breach to catch); a unit seen only in December (must abstain) |

**The answer key** is written before the search runs. It holds the hard constraints the search must
find, the traps it must flag, and the partitions a person judges reasonable. The test checks
constraints first (no false negatives allowed), then traps, then whether a reasonable partition is
on the front.

## Branches, in order

| # | Branch | Job | Size |
|---|---|---|---|
| 1 | `feat/testco-teams` | The added teams, subsidiary, HR store and traps; the org mapping; the answer key | 1–2 weeks |
| 2 | `feat/model-sensitivity` | Field sensitivity classes, with evidence and confirmation; the floors | 1 week |
| 3 | `feat/model-invariants` | Atomic invariants mined from cases, with evidence; one-writer-per-field analysis; synchronous cycle detection | 1–2 weeks |
| 4 | `feat/model-services` | Units, the hard constraints, the measures, the search and its Pareto front, and abstention: `optum model --services` | 2 weeks |
| 5 | `feat/meld-check` | The four-check meld test, lifecycle conflict detection, and per-team policy as an alternative | 1 week |
| 6 | `feat/identity-registry` | The registry as a generated service: crosswalk, ownership, reconciliation | 1–2 weeks |
| 7 | `feat/generate-partition` | Generate a partition's services from the model: per-service stores, contracts, outbox, typed clients, per-service audit chains | 2–3 weeks |
| 8 | `feat/partition-drills` | Replay, outage, breach and move drills on a mirror, with verdicts and coverage | 1–2 weeks |
| 9 | Suite and console | A Services view in the builder's suite (services as platforms, boundaries as walls labelled with their degree), and the measures per partition in the console | with 4 and 8 |
| 10 | `feat/overviews` | The management and the IT/security overviews, generated with the services, read-only, access per view audited | with 7 |
| 10b | `feat/service-ops` | Hooks in every generated service (health, metrics, logs, security events, audit export); integration with the customer's identity provider and monitoring; **proposed** access policies and monitors as reviewable config (the customer applies them); a read-only check that what runs matches what they applied | with 7 |
| 11 | `feat/demo-company` | The demo: the grown test company run as a scripted, clickable engagement for prospects, one team's stage end to end | after 8 |

**Gate:**
- On the grown test company, every hard constraint in the answer key is found and every trap is
  flagged.
- A partition a person judges reasonable is on the front, and every partition on the front passes
  all four drills.
- One team switches to its services through all five stage steps, with a rehearsed rollback.
- Before and after numbers are reported per team: systems per team, screens per case, copies of
  each entity, access surface, and subscriptions.

## Risks

| Risk | What to do |
|---|---|
| **Conway's law in reverse:** boundaries copy today's org chart, flaws and all | Units are capabilities, not teams; team affinity is only one term; a reorganisation is replayed as a what-if to show which boundaries it would move |
| **A distributed monolith:** services so coupled that every case crosses every boundary | Crossings per case on the front, and synchronous ones counted apart; the smallest feasible partition is always shown as the baseline |
| **Splitting too early** | One service per legal entity, plus the floors, is the default; splits beyond that need a measured gain in systems per team or blast radius |
| **Inferred sensitivity or invariants are wrong** | Nothing inferred is used until a person confirms it; unconfirmed items are shown as such, and the partition is marked provisional |
| **Team analysis singles out people** | The rules of [capabilities.md §8](capabilities.md): minimum group sizes, pseudonymous actors, raw numbers only, opt-in per-person views |
| **Cross-service consistency bugs** | The outbox by default, sagas only for confirmed invariants, daily reconciliation per sync link, and the replay drill before any switch |
| **The model drifts as the company changes** | Staleness checks exist already; a partition records the inputs it rests on and is re-measured when they change |

## Decisions for you

- **The default service count:** one per legal entity plus the floors, splitting further only on a
  measured gain (proposed), or one per team from the start.
- **Whether per-team policy in one service is the default for lifecycle variants** (proposed), or
  separate services.
- **The grown test company's shape:** the five teams, the EU subsidiary and the HR store above, or
  a business type the interviews point to.
- **The first team for the demo:** which part of the made-up business to stage first (proposed:
  customer care: leads, VIPs and the help desk; it touches personal data but not money or tax).
- **Thresholds:** the minimum coverage before a unit is placed, and the minimum team size for team
  numbers (5 by default, as in capabilities.md).
