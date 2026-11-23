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
lists where Optum would go blind. It was written from background knowledge, so its specifics need
checking. Measuring one tool at a time turns that list into numbers, and into fixes that hold.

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
   | integration drills | for the tool kept: retries without double writes, catching up after missed webhooks, backing off under rate limits, noticing an API version change, replaying recorded days in the sandbox |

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
