# Plan: the SaaS plateau loop

*Draft of 2026-11-22. The [plateau loop](plateau.md) for real SaaS tools: one at a time, on each
tool's free developer sandbox, scored against an answer key until the score stops improving. It
answers, per tool, three questions:*
- *what Optum can see;*
- *what it can't, and whether it says so;*
- *whether it can live alongside the tool when the tool is kept.*

## Why

The test company runs open-source stand-ins behind our own recorder, which is the easy case. Real
SaaS runs its own logic (automations, scripts, scheduled jobs, AI features), talks to other SaaS
directly, and limits what it exposes by plan tier and by its terms. A desk review of 15 popular tools
lists where Optum would go blind, and grades how well each tool can be lived with when it's kept
([the desk review](../notes/2026-11-22-saas-desk-review.md)). It was written from background
knowledge, so its specifics need checking. Measuring one tool at a time turns that list into numbers, and into fixes that hold.

## Each round, per tool

1. **A sandbox, never production.** The tool's free developer account: a Salesforce developer org,
   Stripe test mode, a HubSpot developer account, a Shopify development store, the Xero demo company,
   a Microsoft 365 developer tenant, a ServiceNow personal instance. The rules:
   - **you create the accounts:** Optum, and I, don't sign up for services;
   - **credentials** live in a local secrets file outside the repository;
   - **data is throwaway:** only data the scenario makes.
2. **Its terms, read first.** Developer terms usually allow building and testing integrations; the
   "competing product" and benchmarking clauses still apply ([ip-clean-room.md](ip-clean-room.md)).
   They're recorded in the tool's profile. Results aren't published as benchmarks of the vendor.
3. **A scenario with an answer key.** A scripted workload, run by the harness against the sandbox,
   where everything that happens is known:
   - **the calls the "company" makes:** create, update, set status, the way the test company's
     driver does;
   - **automations configured in the sandbox:** a Flow, a workflow, a trigger, a rule, each with what
     it changes and when;
   - **a scheduled job, a bulk import, a vendor-to-vendor path,** where the tool has one.
   
   The answer key lists each operation, lifecycle and automation, and which writes each one causes.
4. **Observed every way Optum can:**
   - the recorder on the scenario's own calls;
   - the tool's audit log and change feed;
   - its exported definitions (Flow XML, workflow JSON, scripts);
   - its published API description.
   
   Personal data is pseudonymised at capture, as always.
5. **Scored, per kind, never only the total:**

   | Measure | Against the answer key |
   |---|---|
   | operations learned | recall and precision |
   | lifecycles | statuses and transitions found |
   | writes explained | each write attributed to a company call, to a named automation (linked to its definition), or **left unexplained** |
   | blind spots named | each thing Optum can't see is *reported* as unseen (an unexplained write, an AI feature, vendor-managed logic), not silently missed or guessed |
   | usage share | the scenario's use against what the tool offers |
   | integration drills | for the tool kept, the standard adapter drills (below) |

6. **Fix at the right layer, prefer the general fix:**
   - **the layers:** the recorder, `optum infer`, the model, an adapter for an exported format, or
     the scenario itself;
   - **general:** a fix is general when it shows on two tools, or follows the tool category's own
     rules;
   - **a regression fixture per fix:** a scrubbed slice of the sandbox's traffic or export.
7. **Held-out tools.** Some tools are set aside and nobody looks at them while fixing. They check that
   a fix generalises, as the held-out repositories do.
8. **Plateau.** A tool has plateaued when what's left is beyond reach: AI features, vendor-managed
   rules, logic with no export and no effect. Those must be *named in the output*, never guessed.
   Then the next tool.

**The standard adapter drills,** for any tool that's kept. Each is run against the sandbox and must
pass before an adapter is trusted:
- **a retried write isn't doubled:** an idempotency key, or an external-id upsert;
- **missed webhooks are caught up:** webhooks are dropped on purpose, and the scheduled "changed
  since" pass must recover every change. Webhooks are hints, deduped by event id;
- **rate limits are honoured:** the scenario is pushed past the limit, and the adapter backs off by
  the tool's own headers without losing writes;
- **no double processing:** a write by the owned service mustn't set off the tool's own automation a
  second time (echo suppression, a bypass flag, or a filter on the integration user);
- **compensation across objects:** a failure half way through a multi-object change is undone by
  compensating actions, since no tool offers atomicity across objects;
- **the token lifecycle:** a dedicated integration identity, never a person; tokens refreshed, and a
  revoked token reported, not retried forever;
- **a version change is noticed:** the API version is pinned, and a weekly schema check against the
  sandbox flags a change before it breaks anything (deprecation headers, changelogs);
- **replay from contracts:** recorded days replayed against the sandbox, with ids and tokens mapped,
  not raw bytes.

**Each tool's deliverable: an observability and terms profile,** used in engagement step 2:
- what's visible, and on which plan tier;
- what isn't;
- which exports exist;
- which terms clauses apply;
- an integration grade, for when the tool is kept.

## The order

| # | Tool | Why here | What it tests most |
|---|---|---|---|
| 1 | **Stripe** (test mode) | the nearest to what we have (stripe-mock is already in the test company); a clean API; good webhooks | the recorder on real HTTPS, the events API, integration drills |
| 2 | **Salesforce** (developer org) | the biggest blind spot: Flows and Apex change records with no call from the company | exported definitions (Flow XML, then Apex), change data capture, writes explained by automations |
| 3 | **HubSpot** (developer account) | workflows and custom code actions inside the tool | workflow JSON, an adapter for it, plan-tier limits |
| 4 | **Shopify** (development store) | GraphQL, cost-based limits, Flow, Functions, apps talking to it directly | GraphQL in the recorder, bulk exports, vendor-to-vendor paths |
| 5 | **Microsoft 365** (developer tenant) | Power Automate, the commonest automation at small companies; endpoints not to intercept | flow JSON as an adapter (like n8n), the audit log as the main source |
| 6 | **Xero** (demo company) | small daily limits, bank rules inside | backfill under rate limits, accounting lifecycles |
| held out | **ServiceNow** (personal instance), **Zendesk** (trial) | checks that the fixes generalise | everything above, without tuning on them |

Google Workspace (Apps Script), NetSuite (SuiteScript, paid sandbox), Make and Zapier follow once the
first round shows which layers need the most work.

## Rounds

`python3 testco/saas/<tool>_scenario.py` runs a scenario and writes its answer key.
`python3 testco/saas/score.py <tool>` scores what Optum learns from the recording, and appends the
round to `testco/data/saas/<tool>/rounds.jsonl`.

| Tool | Round | Operations | Resources | Statuses | Tool's own writes explained or named | Usage share |
|---|---|---|---|---|---|---|
| Stripe | 0 (baseline, no fixes) | 16 of 16 (recall and precision 1.0) | 12 of 16 | 0 of 4 | 0 of 33 | 2.6% (16 of 612) |
| Stripe | 1 (scenario A, no feed) | 16 of 16 | **16 of 16** | 3 of 4 | 0 explained, **33 named as unseen** | 2.6% |
| Stripe | 1 (scenario A, with the event feed) | 16 of 16 | 16 of 16 | **4 of 4** | **33 of 33** | 2.6% |
| Stripe | 2 (scenario B, held out, round 1's code unchanged) | 12 of 12 | 12 of 12 | 5 of 5 | 15 of 15; calls around the recorder: 4 attributed, 2 expected | 2.0% |
| Stripe | 3 (both scenarios) | 16 of 16 and 12 of 12 | all | 4 of 4 and 5 of 5 | 33 of 33 and 15 of 15; calls around the recorder 2 of 2, Optum's own setup told apart | 2.6% and 2.0% |
| Shopify | 0 (products only: customers and orders need protected customer data access) | **0 of 6**: one opaque `POST …/graphql.json` | 0 of 6 | 0 of 3 | none in this scenario | no published description loaded |
| Shopify | 1 (GraphQL fields as operations) | 6 of 6, precision 0.75 (the refused attempts) | 6 of 6 | 3 of 3 | | |
| Shopify | 2 (refusals inside an HTTP 200; refused attempts in the key) | 8 of 8, precision 1.0; 2 of 2 refusals seen | 8 of 8 | 3 of 3 | | |
| Shopify | 3 (scenario B, held out: aliases, two fields, a fragment, collections, metafields) | 8 of 8; 1 of 1 refusals | 7 of 8 (a refused mutation, typed from its name alone) | 2 of 2 | | |
| Shopify | 4 (scenario A with orders, held out for orders; evidence-ranked types; `…Status` lifecycles) | 13 of 13 | 13 of 13 | 4 of 5 (`VOIDED` is set by Shopify's background job after the company's last read) | 7 of 11 order events by the company's calls, 4 by Shopify | |

**Round 0's failures, by layer:**
- **`optum infer`, resources:** action endpoints (`POST /invoices/{}/pay`, `/payment_intents/{}/confirm`)
  are read as resources named after the verb. They're actions on the parent record. REST APIs commonly
  use this pattern (Shopify's `/orders/{id}/cancel`, GitHub's `/issues/{id}/lock`), so the fix is
  general.
- **`optum infer`, lifecycles:** only a status the *request* sets is learnt. Stripe sets statuses
  itself and returns them in the *response*, as most SaaS do, so responses must count too.
- **The model, writes:** the tool's own writes (33: renewals, retries, the subscription going past
  due) can't be seen in traffic. The fix has two parts: read the event feed as a source, and until
  then, name what can't be explained rather than miss it silently.

**Rounds 1 to 3, the fixes:**
- **Round 1, `optum infer`, actions:** an operation on `/x/{id}/verb` that answers with that same
  record (same id) is an action on `x`, noted as one. One answering with a new record stays a
  sub-collection. The rule rests on the response, not a list of verbs.
- **Round 1, `optum infer`, statuses:** every status a record type is seen in (`statuses_seen`), not
  only transitions.
- **Round 1, `optum infer --events`:** the tool's event feed, normalised by an adapter
  (`testco/saas/stripe_events.py`). Each event is attributed to a recorded call, a call not recorded,
  or the tool itself, and the statuses events carry count toward lifecycles. Without a feed, the spec
  says the tool's own writes weren't observed.
- **Round 2: scenario B,** held out from round 1. It has a sub-collection, other actions (cancel,
  `DELETE`), an idempotent retry, calls made around the recorder, and a different piece of vendor
  logic (a trial ending). Round 1's fixes held. One new failure: Optum's own setup calls were counted
  as calls not recorded.
- **Round 3:** the harness calls' request ids are kept, so their events are "Optum's own harness".

**Where Stripe stands:** the learning side has plateaued on both scenarios. What's left for Stripe is
the kept-service drills (`optum_platform.kept`) against the real API, and its profile. The round 0
scorer also had a bug (it read transitions in the wrong format), checked and found not to change
round 0's count.

**Shopify rounds 1 to 4, the fixes:**
- **Round 1, GraphQL:** a request whose body holds a `query` is read as its operation type and
  top-level fields. Each field is an operation (`mutation productCreate`), with aliases, fragments
  and several fields per request. Its resource is the record type Shopify's global ids carry
  (`gid://shopify/Product/1`). Statuses come from any record with an id and a `status`.
- **Round 2, refusals:** GraphQL refuses inside an HTTP 200, with the error in the body. Errors are
  counted per operation, by code, and an operation always refused is flagged `always_refused`.
- **Round 4, the record a mutation acts on, by its best evidence:**
  1. an answer key named after the mutation (`refundCreate` → `refund`);
  2. an id the call names (`orderCancel(orderId: …)`);
  3. the first id in the answer;
  4. the name alone.
  
  A later call with better evidence corrects the first. Fields ending in `Status`
  (`displayFinancialStatus`) are lifecycles of their own.

**What Shopify showed, for its profile:**
- **Protected customer data:** customers and orders need an approval beyond the scopes.
- **Bulk operations:** refused for a Dev Dashboard app's client-credentials token.
- **A pinned API version (2025-10) silently answered by a newer one (2026-01):** exactly what the
  version check is for.
- **A mutation straight after `orderCreate` must wait:** Shopify finishes an order in the background.
- **The access token is redacted** in the recording.

**Next for Shopify:** read its published GraphQL schema (introspection). That types refused
mutations properly (the round 3 miss), and gives Shopify a usage share. Then Shopify's event feed
or webhooks, for writes like `VOIDED`.
**Kept-service drills, Stripe (2026-11-23):** `python3 testco/saas/stripe_kept_drills.py` drills the
adapter toolkit against the real test-mode API: all seven drills pass (idempotent write, inbox,
reconcile over events, echo skip with an outside change handled, a real 429 burst through backoff,
version contracts, sagas). Stripe's grade of A is confirmed for criteria 1 to 5 and 7; 6 and 8 weren't
drilled. One gap found: a removed request parameter isn't caught by the response contract check. See
[the Stripe profile](../notes/saas-profiles/stripe.md).

## What it needs built first

| Piece | For |
|---|---|
| the recorder in egress mode for real HTTPS, with GraphQL and gRPC noted as such | every tool |
| audit-log and change-feed input, beside traffic | Salesforce, Microsoft 365, Zendesk |
| "unexplained write" as a named finding in `optum infer` and the model | every tool with automations |
| an adapter per exported format, through the adapter protocol | Flow XML, HubSpot workflows, Power Automate JSON |
| the scenario runner and answer-key scorer, like `tests/plateau/compare.py` | every round |
| the profile template | every tool |

## Decisions for you

- **Accounts:** you create the developer accounts (each needs an email and acceptance of its terms),
  starting with Stripe test mode and a Salesforce developer org.
- **Order:** Stripe first as the warm-up, or straight to Salesforce, where the blind spots are?
