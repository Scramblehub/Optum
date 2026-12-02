# Plan: what Optum still needs, for its end goal

*Draft of 2026-11-23. The end goal, in the user's words:*

> *Deliver a product that unifies all wasteful software into an in-house or Optum maintained system
> that keeps crucial services and saves the company money, all while improving workflows. Better
> yet, become the replaced subscription or license for these companies at a reduced rate from what
> they were already paying by offering continual services and support.*

*This sets that goal against what Optum has, and against the [market
research](../notes/2026-11-23-market-research.md). The gaps are ranked, most important first.*

## Where Optum stands

**Strong already, and rare in the market:**
- **Evidence:** every number has its basis.
- **Usage measured at the feature level:** no competitor publishes this; the industry counts only
  unused licences.
- **Generation on platform standards,** with drills.
- **Proof by replay, and reversible stages** with two-person approvals.
- **The kept-service toolkit,** with Stripe at A.
- **The loop back.**
- **Personal data requests.**
- **The SaaS plateau loop on real tools,** Stripe and Shopify so far.

**The finding that frames everything:** no competitor runs the whole loop. The market's fear is a
vendor that vanishes (Productiv shut down with four days' notice and deleted its customers' data).
And AI is making "build a replacement" cheap for everyone, so **the build itself won't set Optum
apart. The measurement, the proof and the trust will.**

## The gaps, ranked

### 1. Trust and continuity, as product features

The buyer's first question will be "what if you disappear?" Today Optum has the principle (the
customer owns the code and data; the offboarding plan), but nothing that proves it.

- **An exit drill:**
  - hand everything over (the code, data and model, the runbooks, the audit chains, all in open
    formats);
  - stand the system up from that alone, with no Optum access;
  - check it runs the recorded days.
  
  This is testable on the test company now. It's the strongest answer to "Productiv".
- **Continuity terms:**
  - source and data escrow, or the customer's own repository from the first commit (already planned);
  - an export always one command away;
  - a notice period and a hand-over obligation in the contract.
- **The customer's own infrastructure is the default,** with Optum-hosted an option. Lock-in fear,
  the EU Data Act's switching rules and the data-protection position all point that way.

### 2. Find the waste the customer doesn't know about (discovery)

*Built (2026-12-02): `optum discover` (sign-in logs, expense and card exports, the egress host list
and seat counts, matched to the vendor catalog: each tool's monthly cost and cadence, its next renewal
estimated from the charges, its users and active users by team, never named, its unused seats and
their cost, whether the deployment declares it; what the catalog doesn't know, listed to check).
Left: admin APIs read directly (seats come as a file), invoices in a mailbox, contracts' notice periods.*

Optum learns tools that are declared in the deployment file. But business units, not IT, control 81%
of SaaS spend. Most of the waste is in tools nobody listed. Missing:

- **SaaS discovery from:**
  - the sign-in provider's logs (Okta, Entra, Google);
  - expense and card exports;
  - invoices in a finance mailbox;
  - the egress proxy's host list.
  
  The result is every tool, its cost, its users and its renewal date.
- **Seats per person,** from each tool's admin API or the sign-in logs. That gives right-sizing
  (unused seats, plans above need) at the team level, people pseudonymous, as already agreed.
- **A subscriptions calendar:** renewals, notice periods, prices, from the contracts. Already planned
  in the engagement plan, step 7.

This is also what an Audit is compared against: SaaS management tools sell discovery and seats from
£75 a month. Optum's Audit must do at least that, and then the feature-level usage and overlap that
they don't.

### 3. A savings ledger the customer trusts

*Built (2026-12-02): `optum ledger` (from real invoices: a CSV or JSON-lines export; baselines per
retired tool naming their invoices; month by month, saved, Optum's costs with a risk margin, net and
cumulative; findings for a tool billed after it was retired and a vendor nobody declared; the
subscription priced from complexity and size, capped below the old bill, with the margin shown apart;
two currencies refused). Left: reading invoices from a finance mailbox (PDFs), and contracts for
renewal dates.*

The subscription is priced from the old bill, so **the baseline is the trust anchor.** `optum cost`
exists, but runs on illustrative prices. Missing:

- **The baseline from real invoices and contracts,** never typed by hand.
- **A savings ledger:** each month, what was paid before against now, per tool retired, with every
  figure's basis. That turns the scorecard into a statement the CFO signs off on.
- **Optum's own costs in the comparison, honestly:**
  - hosting;
  - maintenance;
  - the care plan;
  - the risk margin.
  
  The research calls maintenance "the unpriced liability"; competitors leave it out. A business case
  without it would mislead.
- **A pricing calculator:** the Optum subscription priced below the old bill, with the margin shown
  internally. The terms are flat, with a savings guarantee; gain-share only where the baseline is
  clean.

### 4. Optum Audit as a product of its own

*Built (2026-12-02): `optum audit-report` (one document from `optum discover`, `optum model` and,
when there is one, `optum ledger`: the tools, those nobody declared, the renewals coming, work done
more than once, usage of what is paid for, and proposed stages cheapest to act on first (right-size
seats, cancel what isn't used, consolidate tools doing the same job, retire the glue that could go),
each with its saving and basis, no tool counted twice and no cost guessed). Left: the quick read-only
setup (admin APIs and sign-in providers read directly), and pricing the Audit itself.*

Audit is the way in: cheap to buy (under about $50k avoids the deepest reviews), quick, and it
produces the baseline. Today it's a list of commands. Missing:

- **`optum audit-report`:** one run, one document. It brings together:
  - discovery (2);
  - seats and right-sizing;
  - usage share per tool;
  - overlap;
  - waste found in the glue;
  - the renewals calendar;
  - a proposal of stages;
  - the savings each would bring, with their basis.
- **Fast to set up:** read-only identities, sign-in logs and admin APIs first. Traffic recording
  comes only when the customer wants the deeper findings.
- **Priced against the small-end anchors,** with the feature-level findings as the difference.

### 5. Running it for the customer (the Optum-maintained path)

Becoming "the subscription" means operating many systems for each customer, which concentrates their
risk on Optum. Missing:

- **Operations:**
  - the hooks and monitors (hooks built in every generated service; monitors proposed by `optum monitors`);
  - an on-call and incident process;
  - status reporting;
  - a 99.9% target with credits.
- **Isolation:** each customer separate, and each service separate, so one failure stays small.
  Kept SaaS go on working if an owned service is down.
- **The care plan made concrete:** dependency updates, security patches, platform upgrades and API
  drift fixes for kept tools (the version checks found drift on Stripe and Shopify within a day),
  each on a schedule, with its own drill.
- **Backup and restore across the whole system,** not only one service (each service's drills exist).

### 6. A compliance floor

A six-figure subscription meets a CFO's sign-off and a full risk assessment. Needed before the first
paying customer:

- **A DPA template:** Optum as processor (GDPR Art. 28), covering the recorded replay days, which are
  personal data.
- **A list of sub-processors,** and a retention and deletion policy (largely built).
- **SOC 2:** Type I first, then Type II, about $25–60k in year one. The access plan, audit chains,
  approvals and drills are much of the evidence already.
- **Insurance:** tech E&O and cyber cover, and a liability cap in the contract.
- **Legal review of** the Data Act's switching rules and the Cyber Resilience Act for code Optum
  hands over or hosts. Also the terms of each SaaS observed ([ip-clean-room.md](ip-clean-room.md)).
- **Generated code checked for security in the gate** (*built 2026-12-02: `optum check-service`, run by
  `optum generate` on everything it writes; secrets, dangerous calls and unreviewed dependencies, in
  Python and JavaScript; offline, so known vulnerabilities in dependencies aren't looked up, and flaws
  that need data flow aren't seen. On the test company it flags one real case: the owned lists service
  builds a delete's table and column names into SQL with an f-string*):
  - static analysis;
  - a dependency scan;
  - a secrets scan.
  
  AI-generated code carries more flaws (studies say twice as many), so the gate must catch them
  before the polish.

### 7. Breadth: the tools small companies actually use

The SaaS plateau loop has Stripe (kept) and Shopify. The removal targets come next (kept tools such as payments stay on the
[kept-services](kept-services.md) path):
1. **CRMs:** HubSpot, then Salesforce.
2. **Glue:** Make and Zapier exports, the largest glue footprint. *(Read since 2026-12-02: `Core/adapters/make`, `Core/adapters/zapier`, as n8n is; on exports written to the documented shape, a customer's still to come.)*
3. **Spreadsheets as databases:** Airtable and Google Sheets. Spreadsheets are the most common app in
   Zapier's 20M workflows.
4. **Forms and scheduling.**
5. **Accounting ledgers as kept tools:** QuickBooks, Xero.
6. **The sign-in providers,** for discovery.

Each comes with its profile and grade.

### 8. Margins: automate the engagement

Managed IT's best-in-class services margin is about 49%. If each engagement needs heavy hand work,
the subscription can't undercut the old bill and still pay. Missing, all already planned:
- the gate as one command (built: `optum gate`);
- the polish session;
- the access plan generated (built: `optum access-plan`);
- stages run from the harness with approvals;
- reports assembled automatically.

The measure: hours per engagement, tracked from the trial on.

### 9. Prove the segment

The research found no data on which industries are most fragmented, and its evidence cuts against
the "light manufacturing" guess. So:
- run the December trial;
- run five to ten Audits on real companies;
- choose the segment from what they show.

Publish anonymised overlap and feature-usage benchmarks from Audits. Nobody else has that data, and
it is marketing in itself.

### 10. Product work already known

Each stays on its own list:
- the model applying confirmed workflow edits (done: `optum model --answers`);
- staff screens and seasonal work (after a real run);
- email capture;
- Shopify's schema;
- request-side contract checks (from the Stripe drills) (done, offline: `optum check-requests`);
- terms per system, enforced (done: `optum terms`, withheld at load);
- `optum provenance` (done);
- `optum mcp` and the polish session (done as a POC: `optum mcp setup`, `optum mcp polish`, with `optum gate` and `optum structure`);
- Optum Suite's Compare, Develop and live checks.

## Order

1. **The exit drill (1) and a savings ledger on real invoices (3).** They answer the two questions
   every buyer asks first: what if you vanish, and will I actually save?
2. **Discovery and seats (2), and Optum Audit as one report (4).** The way in, and the baseline.
3. **The CRM rounds (7),** HubSpot first: the first real removal target.
4. **The compliance floor (6),** in parallel, since some of it takes months (SOC 2, insurance).
5. **Operations and margins (5, 8),** shaped by the trial.
6. **The segment (9),** from the trial and the first Audits.

## Decisions (2026-11-23)

- **Hosting:**
  - **The customer's own infrastructure is the default.**
  - **Optum maintaining it is an option for a fee:** it costs Optum servers and people's hours, so
    it's priced as its own service.
  
  This settles the open hosting question in [access-and-permissions.md](access-and-permissions.md).
- **Pricing:** in proportion to the **complexity of the software** and the **size of the company.**
  Complexity is measured by what Optum learns:
  - the systems in scope, and those kept and integrated;
  - the workflows and their cases;
  - the services generated;
  - the regulated data.
  
  Size is measured by employees, or by the people in the teams in scope. The pricing calculator (gap
  3) works from those measures, so a quote has a basis like every other number. The ceiling stays
  below what the company paid before.
- **Compliance and becoming a business:** SOC 2, insurance and the like start **after the first paying
  pilot.** Before Optum turns into a real business it needs **a team**. Until then, the compliance
  floor (gap 6) is prepared on paper (the DPA template, the sub-processor list, the evidence SOC 2
  will ask for), not bought.
