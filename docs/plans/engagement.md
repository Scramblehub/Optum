# Plan: an engagement, from first call to follow-ups

*Draft of 2026-11-22. What happens, step by step, when a company buys **Optum Teams** for one area
of its business (a team, a branch). The other services are cut from the same steps (below). It strings together what the other plans define:
- [access-and-permissions.md](access-and-permissions.md): access by phase;
- [services-for-teams.md](services-for-teams.md): scope, the two layers, overviews and hooks;
- [phase3.md](phase3.md): the stages;
- [workbench.md](workbench.md): the Suite as the frontend workbench.

It also fills what they leave open. Each step says what exists today and what is still to build.
It's a paper process, to test on the trial company (~Dec 6–13) before any real one.*

## The names, and what each service covers

**Optum** is the whole. It has two parts:
- **Optum Workshop:** the back-end process: learning, finding the waste, generating, the gate and the
  polish.
- **Optum Suite:** the frontend workbench: the proposal shown, Compare, Develop and the checks.

They meet only at versioned hand-off files ([workbench.md](workbench.md), "Two sides").

| Service | For | Steps it covers |
|---|---|---|
| **Optum Solo** | one person, or a small business with one team | all of them, lighter: one sitting for scoping, a shorter observation, usually one stage |
| **Optum Teams** | one team or branch of a larger company | all of them (this plan) |
| **Optum Overhaul** | the whole company | Teams, repeated team by team on one company model, with the overviews across them |
| **Optum Audit** | a company that wants the findings, not the build | 0 to 4 only: we install, observe, learn and present the findings and the proposal. Nothing is built or switched, and the access ends after step 4 |

## The shape of it

| # | Step | Roughly | The customer's people involved |
|---|---|---|---|
| 0 | Scoping and agreement | 1–2 weeks | sponsor, team lead, IT, security, data protection |
| 1 | Installing Optum | days | IT |
| 2 | Observing | 2–6 weeks (a full business cycle) | the team, working as usual |
| 3 | Learning and finding the waste | 1–2 weeks, overlapping 2 | none (results reviewed in the Suite) |
| 4 | The proposal, in the Suite | 1 week | sponsor, team lead, the team |
| 5 | Building: back end generated, frontend by developers | per stage | developers |
| 6 | Security, with the customer | runs alongside 5 | IT, security |
| 7 | Phasing SaaS out (and integrating what stays) | per stage, timed to the contracts | team lead, finance |
| 8 | Verifying | per stage | team lead, approvers |
| 9 | Preferences | alongside 5 and 10 | the team |
| 10 | Delivery and onboarding | per stage | the team, IT |
| 11 | After delivery: monitoring, the loop back, follow-ups | ongoing | team lead, IT |
| 12 | Attached services | ongoing | as chosen |

One team at a time. A second team is a new engagement on the same company model
([services-for-teams.md](services-for-teams.md), "Starting with one team").

---

## 0. Scoping and agreement

**What's agreed, in writing, before anything is installed:**
- **Scope:** the team, its business cases (orders, sign-ups, tickets), and the systems those cases
  touch, as a list of hosts and tools. Anything not on the list isn't observed.
- **The access plan:** which Optum identity gets what, for how long, per phase
  ([access-and-permissions.md](access-and-permissions.md)). Optum generates it from the scope
  (`optum access-plan`, still to build); the customer's security team approves it.
- **The data agreement:**
  - what's recorded and what's never recorded (step 2);
  - pseudonymisation under a key the company holds;
  - 30-day retention;
  - personal data requests handled with `optum person`;
  - where everything lives: inside the company's own environment.
- **People data rule, in the contract:** the per-person layer is for design only. It is pseudonymous,
  never shown per named person, and never used to evaluate anyone's performance. Where the law needs
  it (works councils, staff consultation), the company consults first.
- **Each tool's terms:** what each in-scope tool's terms allow (observing, exporting, automated
  access, reverse engineering, building a substitute), read and signed off by the customer's counsel
  ([ip-clean-room.md](ip-clean-room.md)). A tool whose terms forbid observing it isn't observed.
- **The baseline:** what the team's SaaS costs today, the renewal dates and notice periods (these set
  step 7's timeline), and who approves changes.
- **Interviews:** the team lead and two or three of the team say how the work runs and what hurts.
  Their answers are declared evidence: the company answers file (to build: next on the gap list).

**Exists:** the deployment file, the approvals, the audit chain. **To build:** `optum access-plan`,
the company answers file, and an engagement checklist template.

## 1. Installing Optum

Optum is installed where the company's data already is, never on Optum's servers:
- **Optum** (Workshop and Suite) runs as one unprivileged container or VM in the company's cloud
  account or server room. It has a read-only filesystem, no Docker access, and outbound traffic only
  to the hosts in the access plan.
- **The recorder** sits on the network path to the in-scope systems. The company's operations team
  places it as a gateway or sidecar, or exports traffic logs (HAR, API gateway logs) instead. It
  holds no credentials. The pseudonymiser in front of it holds the company's key and is run by the
  company.
- **Code access** is read-only on the repositories and tool exports in scope (`optum-reader`).
- **Nothing goes on staff computers by default.** Most of what Optum learns comes from the systems'
  side: their traffic, APIs, audit logs and exports. An agent on employees' machines is needed only
  for desktop software with no server side worth watching.
- **When something must run on work machines:**
  - a managed browser extension for screen-level capture (step 2, optional);
  - a tracer for a desktop program.
  
  Either is deployed by the company's IT through their device management (MDM): signed, visible to
  the user, removable by IT, and scoped to the in-scope apps.

**Personal devices are never touched.** No install, no profile, no certificate on a phone or laptop
the company doesn't own:
- **Staff use the in-scope systems from personal devices:** that use is seen where it lands, on the
  system's side (its traffic through the gateway, its own audit log), never on the device.
- **The company runs managed work profiles** (Android work profile, iOS user enrolment): only the
  work profile's managed apps are ever in scope. The personal side is invisible, by the platform's
  own design.
- **Anything a person does on a personal device outside the company's systems is out of Optum's
  reach,** and that's the point.

**Exists:** the recorder, the tracers (Python, JS), the static frontends. **To build:** the
locked-down deployment profile ([access-and-permissions.md](access-and-permissions.md) item 6) and an
install guide per hosting option.

## 2. Observing: what's tracked, and what's ignored

Observation is **default-deny**: a host, a field or an event is recorded only once it's on the
reviewed scope.

| Tracked | Ignored, never recorded |
|---|---|
| calls to and from the in-scope systems (the method, the path, the fields' names and shapes) | any host not on the scope list: personal browsing, other teams' tools, streaming, banking |
| the business cases: which record, which step, when, by which actor | email and chat *contents* (an email tool in scope is seen as "sent a quote", not what it said) |
| values only on allow-listed fields (a status, an amount, a product code) | keystrokes, screenshots, screen recordings, webcams, microphones |
| who did a step, as a pseudonymous token, in two layers: the team, and the person | location, device details beyond "managed or not", anything on personal devices |
| from other teams: their *writes* to the in-scope records, collapsed into one "outside the team" token | other teams' reads, and anything of theirs on records outside scope |
| time spent waiting between steps (from the cases) | time at the desk, idle time, activity scores of any kind |

**Not storing or leaking what the company doesn't need:**
- **At capture, not after:**
  - secrets are redacted;
  - personal values (emails, names, phones, addresses, logins) are replaced with keyed tokens;
  - a field off the allow-list keeps its name and type, and its value is dropped.
  
  Done: `testco/observe/record.py`.
- **Specs and models hold no values,** only operations, field names, types and counts. They are what
  gets shared with developers.
- **Retention:** recordings expire (30 days by default), with proof of deletion (`optum recordings`).
- **One person's data:** found, exported or erased on request across every system, with the
  customer's rules (`optum person`, [person-requests.md](../person-requests.md)). The platform's
  audit holds references, never emails, so erasure reaches it too.
- **Minimum group size:** no team figure is shown for a group smaller than the agreed minimum.
- **Nothing leaves the company's environment** unless the company exports it (a report, a count).

**SaaS where we can't see the code.** Most of a team's tools are someone else's servers. Optum
never needs their code: it learns a tool from what crosses to and from it. How reliable each channel
is:

| Channel | What it sees | How reliable | State |
|---|---|---|---|
| **The company's own code and glue calling a SaaS API** | every call, request and answer, via an egress proxy or the company's API gateway (TLS ended there, with the company's own certificate, on servers the company runs) | **high:** this is how the test company is recorded, and `optum infer` learns each tool's behaviour from it | built (the recorder); the egress profile for real HTTPS SaaS is to build |
| **Staff using a SaaS in the browser** | the web app's own calls to its back end (its internal API), learnt like any other | **high when captured**; continuous capture needs the company's TLS-inspecting proxy on managed devices, or the managed browser extension | HAR import built; continuous capture to build |
| **The vendor's own records** | audit logs, event APIs, webhook and integration settings (Stripe's events, a CRM's audit trail) | **high for what they cover;** the only window on what a SaaS does on its own | adapters per vendor, to build |
| **SaaS talking to SaaS directly** (a payment provider's webhook to the shop, an integration platform) | never crosses the company's network. Seen through the vendors' records (above), and through its *effects*: a record appearing in one tool with no call the company made | **medium:** the effects are reliable, the cause is inferred | the model already lists writes no component made ("outside the code"); a named finding is to build |
| **Published descriptions** | everything a tool offers (OpenAPI, route indexes, schema endpoints) | **high for the denominator** of how much is used | built (`fetch_contracts.py`, `--contracts`) |
| **The vendor's internal logic** (a scoring algorithm) | only its outputs, on the customer's own records | **as behaviour only**, and only where the tool's terms allow it ([ip-clean-room.md](ip-clean-room.md)) | by design: rebuilt from the customer's needs, not copied |

The blind spot that's left: work a SaaS does entirely inside itself, with no event, no log and no
effect in another system. That's what the interviews and the company answers file are for.

**Large programs that run many functions.** A program the team depends on (an in-house system, a
monolith, a desktop app) isn't watched function by function in production:
- **Static first:** the graph (`optum graph`, Python, JS/TS, C, binaries) maps every function, call
  and data access without running anything. A large program is cut to what the team's cases reach,
  starting from the entry points the traffic shows.
- **Traced in a copy, not in production:** the company's code runs under the tracers in a staging
  environment, replaying recorded cases. The trace confirms which functions each case runs
  (`optum verify` scores static against observed).
- **Rolled up:** functions → components → capabilities ("billing", "the order lifecycle"). People
  read capabilities, and the function-level detail is there to drill into.
- **Existing telemetry is used where there is some:** if the program already emits OpenTelemetry
  traces, Optum reads those instead of adding its own.
- **Sampling** for very busy programs: every distinct path is kept, and repeats of the same path are
  counted, not stored.

**Exists:** recorder, pseudonymisation, retention, the graph, the tracers, verify, capabilities,
`optum person`. **To build:** the field allow-list as a reviewed file (default-deny), OpenTelemetry
input, sampling, and the browser extension (only if the trial shows screen-level data is worth it).

## 3. Learning and finding the waste

Run on the recorded window, inside the company:
- `optum infer`: what each tool does, from its traffic;
- `optum model`: each component and what could go, workflows, capabilities, the simplicity figures;
- `optum model --contracts`: how much of each paid service is used (accounting 3 of 280 kinds of
  record, on the test company);
- `optum link`: where each person is kept;
- `optum plan-service`: what a replacement for each component must do;
- `optum proposal`: the proposed layout, the data merging, the optimizations;
- `optum cost`: owning against the SaaS, every line with its basis;
- `optum scorecard`: every number in one place.

**Charting per employee and per team.** Every figure is kept at two levels: the team as one, and each
person in it under a pseudonymous token.
- **Team charts:** cases, cycle times, where cases wait, errors, each tool's share of the work, cost.
- **Per-person charts:** the same figures, shown as a **spread**: the median person, the range, and how
  much of the total the busiest person accounts for. A figure where one person makes up more than half
  is marked "concentrated", and the design is checked against the median person instead.
- **What per-person data is for:** designing the service for how most of the team works, so one
  person's habit doesn't skew it. It is never for ranking or watching people. Management sees team
  figures; the per-person layer is anonymous and kept for design.

**Exists:** all of the commands above. **To build:** the per-person layer in the model and the
suite (`feat/testco-teams`), and the concentration flag.

## 4. The proposal, in the Suite

The Suite shows the results to the sponsor, the team lead and the team:
- **Scene:** today's systems against the proposed ones; what's retired, what's kept, what's new.
- **Flows:** each case's path today against the proposed path, step by step.
- **Compare** (to build: next suite work): side by side, with the numbers and their basis. This is
  for the A/B demonstration.
- **The data section:** what stops being stored twice; regulated records never merged.
- **Optimizations:** listed apart, each with its evidence, and none trusted until replayed.
- **The scorecard:** every number, with its trend.

The customer decides: which stage first, which optimizations to rehearse, and which SaaS to keep.

## 5. Building: the back end generated, the frontend by developers

- **Back end:** `optum generate` builds each service from its approved plan, on the platform standards:
  - transactions, idempotency and a hash-chained audit;
  - migrations, backup and retention;
  - health, metrics and security-event hooks.
- **Gate, then polish** ([polish-layer.md](polish-layer.md)): our own checks run on the generated stack,
  and an obvious mistake goes back to Optum to fix and generate again. When the checks pass, a model
  over MCP improves the stack with the Optum engineer and the customer's IT lead or CTO: naming,
  organisation, small fixes, quality of life. Each change is tested, and a person approves it.
  Nothing goes back to the generator after that: the polished stack is the source of truth.
- **Features no recorded workflow has** become a feature service, built by the feature team or the
  project's back-end crew, and attached through the same contracts ([polish-layer.md](polish-layer.md) §4).
- **Two sides from here, two models** ([workbench.md](workbench.md), "Two sides"): Optum Workshop
  (the back end, with the polish model) and Optum Suite (the frontend, with its own model, only
  for frontend work). They meet only at versioned, read-only hand-off files: the contracts, the
  proposals and the mock back end. The frontend asks the back end for changes; it never edits it.
- **Frontend: the developers'.** Optum proposes the architecture (screens per role, what each needs
  from the back end, the flows) and never writes UI code. The Suite's Develop tab is the workbench
  ([workbench.md](workbench.md)): their editor, a live view of the frontend so far, and checks.
  - **What the checks are:** after each build, or on demand, Optum checks the frontend against the
    back end's contracts and the proposed flows. Anything broken is marked on the live page itself,
    not only in the editor.
- **The repository is the customer's from the first commit,** reviewed and merged by their process.

**Exists:** generate, the platform, the Suite's base. **To build:** the Develop tab, the live checks,
and hooks in generated services ([services-for-teams.md](services-for-teams.md)).

## 6. Security, with the customer

The customer decides security; Optum proposes and integrates, never sets it up itself:
- **Proposed access policy per service:** least privilege, roles observed in the old tools, operating
  kept apart from investigating. It's reviewable config with the evidence for each line. The customer
  reviews it, changes it, and applies it in their own tools.
- **Sign-in through their identity provider** (OIDC or SAML) and their groups. Optum creates no users.
- **Hooks into their tools:** metrics and traces (OpenTelemetry), security events to their SIEM,
  alerts to their pager. They choose what's wired and the thresholds.
- **A security pack for their review:**
  - the threat model per identity;
  - the dependency list (SBOM) and how updates arrive;
  - the access plan;
  - the audit chains;
  - the drills' results.
  
  Their team or a third party may test the services before go-live (a pentest).
- **Kill switch:** one command revokes every Optum identity and falls back to the old systems.
- **Optum checks what runs against what it proposed, read-only,** and shows the differences. A
  difference is the customer's choice, not drift to undo.

**To build:** the threat model, the SBOM in the build, the policy export formats, and the security
pack as one document.

## 7. Phasing SaaS out, and integrating what stays

**The phase-out plan is driven by the contracts.** For each SaaS in scope:
- its renewal date, notice period, and the data export it allows;
- the stage that replaces it;
- the timeline: shadow, reconcile and switch finished before the notice date, with the fallback still
  possible until retire.

Paying for a month of overlap is cheaper than renewing for a year by accident. Each tool is retired
in the same steps:

1. **Shadow:** the new service runs alongside and writes nothing.
2. **Reconcile:** the two sides agree, case by case.
3. **Switch:** with two approvals for regulated data.
4. **Fallback:** rehearsed; it needs no approval.
5. **Retire:** the tool's data is exported and archived first, with retention rules and personal data
   rules applied to the archive. Then the subscription goes.

**SaaS that can't be replaced** (payments, a regulated ledger, a tool another team depends on) stays,
behind an adapter:
- a contract learnt from its traffic (`optum infer`) and its published description;
- monitors when it answers in a shape the contract doesn't have;
- the identity registry linking its records to the owned ones;
- a note of what it costs against what's used. It's a candidate for a later stage if its usage share
  stays small.

**To build:** a subscriptions calendar (renewals, notice, export windows) feeding the stage plan, and
the archive step on retire.

## 8. Verifying the back end

Nothing switches on trust:
- **Replay:** recorded days through the new service, against what the old glue did. Stage 2's leads:
  38 of 38 cases agreed.
- **Reconcile:** the shadow's would-be writes against what really happened.
- **The drills:** kill mid-write, idempotency, backup and restore, migrations down and up, audit,
  revert, retention, personal data requests.
- **Contract checks:** the new service's operations against the old glue's.
- **Regulated records:** fingerprinted before and after every step.
- **Canary** (to build): a share of real cases on the new side, for entities where a case stays on
  one side.
- **The approvers see all of the above** when they approve.

## 9. Personal preferences

Preferences are expected, and they're kept from bending the design:
- **Layout, views, shortcuts, defaults, notifications:** these are per-person settings in the
  frontend, built by the developers. The back end stores them per user and shares them with no one.
  Changing one changes nothing for anyone else.
- **A preference that changes the workflow** (skip a step, add a field, another order) is a request
  to the team. It goes to the team lead with its evidence: how many of the team work that way (the
  per-person spread), and what it would cost. If accepted, it changes the plan, and the plan is
  replayed again.
- **One person's habit is never the team's default** unless the spread shows it's the team's way too.
- **Accessibility needs** are taken in from the start (step 0's interviews), not handled as
  preferences later.

## 10. Delivery and onboarding

**What's handed over, per stage:**
- **The code:** the services' code in the customer's repository, built and deployed by their
  pipeline.
- **The documents:**
  - the plans, the replays and the drill results;
  - the access policy as they applied it;
  - the runbooks: start and stop, fallback, restore, rotating keys, personal data requests;
  - the audit chains, with their heads published.
- **Optum's access shrinks:** the operator identity is revoked after the switch. What Optum still has
  is listed and time-limited.

**Onboarding the team:**
- **The steps that change, per role:** what the team does differently, stated before the switch.
- **A short session per role, on their own cases;** a one-page sheet; office hours for the first two
  weeks.
- **Gentle starts:** the canary, or one shift first, where the entities allow it. The fallback stays
  ready until retire.
- **IT gets** the runbooks, the hooks and the monitors, and a walk-through of the kill switch.

## 11. After delivery: monitoring, the loop back, follow-ups

- **Monitoring:** the hooks and monitors run in the customer's tools. The overviews give management
  team figures, and IT and security the boundaries and the audit chains.
- **The loop back** (`optum next`, [loop-back.md](../loop-back.md)): after each stage, and on a
  schedule, Optum learns the company again, the services it built included, and lists the next round
  of waste:
  - each finding is new, still there, or gone;
  - after stage 2 on the test company, it found the lists service re-reading every order every
    10 minutes, and three stage-1 services left running.
- **Scorecard history:** each round appends to the scorecard, so every figure has a trend.
- **A second round, if the customer wants one (an added fee):** the delivered product goes back into
  the process from the beginning, as the company's software. That's more than the loop back, which
  lists findings: Optum observes it, learns it, and simplifies and optimizes it a second time.
  - **It isn't a regeneration in place:** the delivered stack is the *input*, so the polish session's
    names and organisation become the starting vocabulary.
  - **The output is a new version:** it goes through the gate, a new polish session, the hand-off and
    the stages again, with the delivered version as the fallback.
  - **What it pays off on:** after the team has used the product for a while, when real use shows
    what the recorded history couldn't.
- **Follow-ups:**

  | When | What |
  |---|---|
  | 2 weeks | the team's first experience: problems, preferences, anything the old tools did that was missed |
  | 30 days | the first loop-back round and scorecard; fallback window closed and old tool retired, if all is well |
  | 90 days | the before and after against the baseline (cost, cycle time, services paid for); the next stage proposed |
  | 6 and 12 months | the loop back and scorecard; SaaS renewals coming up; the next team |

## 12. Attached services

Each is optional, priced on its own, and useful because Optum already holds the company model:
- **A second round** on the delivered product (step 11), priced as a new round.
- **Feature services:** what the customer asks for that no recorded workflow does, built by people and
  attached ([polish-layer.md](polish-layer.md) §4).
- **Care plan:**
  - updates to the platform and the generated services;
  - fixes;
  - the loop back each quarter.
- **The next stage, and the next team:** each joins the same company model, and no earlier team
  is forced to move.
- **Vendor watch for kept SaaS:**
  - their API changes, caught by the contract monitors;
  - the adapter fixed before it breaks.
- **Personal data requests as a service:** each request handled end to end, with the customer
  approving.
- **Security integration:** the hooks wired into their SIEM and monitoring with their team, plus the
  security pack refreshed for each audit season.
- **Compliance reports:**
  - retention proofs;
  - erasure proofs;
  - the audit chains verified;
  - access reviews (who could read what, against who did).
- **Hosting**, for small companies without their own environment. This changes the data-protection
  position and needs its own terms ([access-and-permissions.md](access-and-permissions.md),
  "Hosting").
- **Training** for new staff and new developers.

## Why customers stay

Replacing Optum isn't one purchase. The services Optum delivers took the place of several SaaS tools
and the glue between them. To leave, a company would have to buy those tools again, connect them
again, and pay the people-hours that costs, and that's before it loses the loop back that keeps
finding waste. A slightly cheaper competitor can't make that up. Each attached service adds to it:
the care plan keeps the services current, vendor watch keeps the kept SaaS connected, and the loop
back keeps finding savings that only someone holding the company model can find.

That position is strongest when leaving is **possible and visibly unattractive**, not blocked:
- **The customer owns the code, the data and the model,** in standard formats, from the first commit
  ([access-and-permissions.md](access-and-permissions.md), "Offboarding").
- **Procurement and security reviews ask for an exit plan.** Data protection law requires data
  portability. Larger buyers walk away from lock-in they can see. Being able to answer "you can leave
  at any time, and here's how" closes those deals.
- **Trust is the product.** Safety and better workflows are what earn it.
  A customer who stays because it's better renews and buys the next team. A customer who stays
  because it's stuck looks for the way out.

So the rule: **easy to leave, never worth it.** The dependence comes from the value delivered and
the services attached, never from withholding anything.

## What to build, from this plan

In order of what an engagement hits first:

| Piece | Step | Notes |
|---|---|---|
| company answers file | 0 | next on the gap list |
| `optum access-plan` | 0, 6 | [access-and-permissions.md](access-and-permissions.md) item 2 |
| field allow-list, default-deny | 2 | replaces the pattern-based default |
| locked-down deployment profile and install guides | 1 | item 6 there |
| per-person layer and concentration flag | 3 | `feat/testco-teams` |
| subscriptions calendar and archive-on-retire | 7 | new |
| security pack: threat model, SBOM, policy export | 6 | new, with item 7 there |
| hooks in generated services | 5, 11 | services-for-teams |
| Compare, Develop tab, live checks | 4, 5 | after the capability work |
| canary | 8, 10 | workbench §4 |
| the gate, the structure check, `optum mcp` | 5 | [polish-layer.md](polish-layer.md) |
| feature-service template | 5, 12 | [polish-layer.md](polish-layer.md) §4 |
| OpenTelemetry input and sampling | 2 | when a large program needs it |
| engagement checklist and runbook templates | 0, 10 | paper first, tried at the trial |
| egress capture profile for real HTTPS SaaS; continuous browser capture | 2 | the recorder, at a real company |
| vendor audit-log and event adapters; "effects with no call" finding | 2, 3 | per vendor, as engagements need them |
| `terms` per system, enforced; terms checklist; `optum provenance`; licences in the function store | 0, 5 | [ip-clean-room.md](ip-clean-room.md) |

## Decisions for you

- **Screen-level capture:** worth a managed browser extension, or are system-side traffic and audit
  logs enough? Suggest: decide after the trial.
- **Minimum group size** for team figures (5 is common), and whether the customer may ever see the
  per-person layer (currently: no).
- **Pricing shape:** per stage, per team, plus attached services as subscriptions.
