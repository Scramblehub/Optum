# Optum — Complete Business Overview

*Working draft. Features marked with an asterisk (\*) are in development and not yet available.*

## The Problem

We are in a software revolution. Almost every business need has an existing subscription, license, or
software product available. While this has made powerful tools accessible to businesses of every
size, it has also created a new problem: software fragmentation.

Companies accumulate subscriptions, overlapping applications, disconnected services, unnecessary
features, and complicated workflows. Employees often have to navigate multiple platforms to
accomplish tasks that could be handled through a much simpler process.

Industry benchmarks suggest that roughly half of purchased SaaS licenses go unused or
underutilized.¹ And even the software people do use is mostly paid-for and untouched.

### By the numbers

Studies that measure real clicks, rather than survey opinions, agree on how little of a product its
users touch:

| Finding | Source |
|---|---|
| **6.4%** of a SaaS product's features drive **80%** of all clicks | Pendo, 6,800 customers (2024)² |
| **80%** of features are rarely or never used | Pendo, 615 subscriptions over 3 months (2019)³ |
| **90%** of users used less than **10%** of the features of Microsoft Word | Microsoft Office telemetry, billions of sessions (2006)⁴ |
| The top **5** commands made up **32%** of all use | Microsoft Office telemetry (2006)⁴ |
| A product's core features are adopted by about **1 user in 4** on average (median 1 in 6) | Userpilot (2025)⁵ |

Two patterns stand out:

- **The measured share is falling.** Vendors ship features faster than people can adopt them; Userpilot
  reports the share of features used falling from about 20% to about 6% in a few years.⁵
- **Asking overstates it.** Surveys of CIOs estimate 30–40% of features used, several times what
  telemetry shows. The waste is larger than the people paying for the software believe.

So a company typically pays for a whole product and uses **5–10%** of it.

Optum measures the same thing inside each customer's own company,\* so the savings case rests on that
company's numbers, not on benchmarks.

It's like ordering a full-course meal, eating the appetizer and sides, then throwing away the steak
and dessert. You're still paying for the entire meal, but only receiving a fraction of its value.

The problem isn't simply how many applications a company owns. It's how much money, time, and
complexity those applications introduce relative to the value they provide.

## The Optum Approach

Optum analyzes how a business operates, how its employees use software, how its systems interact, and
where opportunities for improvement exist.

Rather than providing another isolated analytics platform or consulting report, Optum connects the
entire process: understanding the business, identifying improvements, designing solutions, building
replacements, and validating the results.

Our approach is built around three principles:

### 1. Cut

Identify and eliminate unnecessary expenditure and complexity.

- Unused or underutilized software licenses.
- Redundant subscriptions and overlapping functionality.
- Applications that no longer provide sufficient value.
- Unnecessary integrations, services, and infrastructure.
- Inefficient processes that create avoidable work.

### 2. Combine

Simplify the way employees and systems work together.

- Consolidate overlapping applications and functionality.
- Reduce unnecessary steps and handoffs.
- Simplify complicated workflows and approval processes where appropriate.
- Bring related operations into unified interfaces.
- Reduce the number of platforms employees must navigate.

### 3. Connect

Preserve and integrate the services that provide genuine value.

- Connect essential third-party services.
- Integrate existing systems and databases.
- Establish consistent data flows between applications.
- Build unified interfaces around existing services.
- Replace disconnected components with integrated alternatives when justified.

The objective is not to eliminate software indiscriminately. It is to give businesses the simplest,
most cost-effective system that meets their actual requirements.

**What this usually means in practice:**

- **Candidates to replace:** CRMs, AI tools, and the scripts and automations glued between systems.
  These are often expensive, lightly used, and rebuildable around how the business actually works.
- **Services to keep and connect:** payments (Stripe, for example) and similar regulated
  infrastructure. Replacing those would need infrastructure and approvals that provide no value to
  the business, so Optum integrates them instead.

## Safety, Privacy, and Control

Optum looks closely at how a business runs, so how it handles what it sees matters as much as what
it finds.

- **Read-only observation, scoped by the customer.** Optum observes only the systems and processes
  the customer approves. Nothing outside that scope is collected.
- **Customer-hosted by default.** Analysis runs in the customer's environment. Optum can host and
  maintain it instead, for a fee.
- **Personal data is pseudonymized before anything is stored,** and credentials and secrets are
  redacted.
- **People are measured as teams.** Usage is reported per team, department, or organization. Figures
  for individuals stay anonymous.
- **The customer controls permissions.** Optum proposes access and security configuration as
  reviewable changes, and the customer applies them. Optum never grants itself access.
- **Every decision is recorded:** in a tamper-evident audit log of what was observed, proposed,
  approved and changed.

## How Optum Works

### Phase 1 — Analysis and Discovery

Optum examines the company's technical environment and operational workflows.

This includes:

- Software inventory, subscriptions, and license utilization.
- Application dependencies and integrations.
- Employee and team software usage.\*
- Frontend navigation and accessibility.\*
- Workflow efficiency, task frequency, and handoffs.
- Infrastructure, maintenance, and operational costs.

Analysis can be performed at the individual\*, team, department, or organizational level.

The result is a connected understanding of how the business operates, where inefficiencies exist, and
what opportunities are worth pursuing.

### Phase 2 — Recommendations and Planning

Optum turns the collected information into actionable proposals.

For each opportunity, we evaluate:

- Current operating costs.
- Existing functionality and dependencies.
- Proposed changes or replacements.
- Development and implementation costs.
- Expected maintenance and infrastructure costs.
- Migration complexity and operational risk.
- Estimated time savings and financial return.

Customers can compare alternatives before committing to a particular solution.

Sometimes the best recommendation is to keep an existing service. Other times, combining or replacing
several systems may provide a better long-term result.

### Phase 3 — Design and Development

This is where Optum goes beyond conventional software auditing and analytics.

With Optum Workshop and Optum Suite\*, customers work alongside our developers to design and build the
systems their businesses actually need.

Rather than simply recommending a different product, Optum can help create:

- Custom frontend interfaces.\*
- Backend services and APIs.
- Integrated databases and data pipelines.
- Unified employee workspaces.\*
- Automated workflows.
- Replacements for redundant applications.
- Connections to essential third-party services.

The resulting software is designed around the customer's actual operations rather than forcing
employees to adapt to an assortment of disconnected products.

### Phase 4 — Staging, Testing, and Transition

Replacing established software can be intimidating. Businesses depend on their existing systems, and
an unsuccessful transition can disrupt operations.

Optum addresses this through controlled implementation and validation.

- **Staging:** Test new systems in isolated environments before production deployment.
- **Replay:** Run recorded real work through a new system and compare its results with the old
  system's, case by case, before it handles anything live.
- **A/B testing:**\* Compare existing and proposed experiences or workflows using appropriate user
  groups.
- **Parallel operation:** Run old and new systems simultaneously where practical.
- **Performance validation:** Compare reliability, speed, task completion, and other agreed-upon
  metrics.
- **Progressive migration:** Expand deployment as confidence in the replacement increases.
- **Rollback and recovery:** Maintain versioned releases, recovery points, and procedures for
  restoring previous states.

The goal is to validate improvements before making permanent changes.

### Phase 5 — Verification and Continued Optimization

Optum compares the results against the original baseline.

We measure whether the new system actually delivers the expected improvements:

- Reduced software expenditure.
- Lower infrastructure and maintenance costs.
- Improved workflow efficiency.
- Reduced task completion times.
- Better application accessibility.\*
- Fewer unnecessary handoffs.
- Improved reliability and performance.

**Projected savings and measured savings are tracked separately.** The objective is to demonstrate
actual business value, not simply produce promising estimates.

## The Optum Products

### Optum Workshop

The backend intelligence and engineering environment.

Workshop observes, analyzes, and reconstructs software systems and their relationships. It provides
the technical foundation for understanding dependencies, identifying inefficiencies, and developing
replacement systems.

### Optum Suite\*

The frontend development and design environment.

Suite provides the tools for designing, building, and interacting with the systems Optum develops. It
helps customers and developers construct interfaces and workflows around actual business
requirements.

### Customer Environment\*

A customer-facing view of their business and its systems.

Customers can explore their software, workflows, dependencies, and inefficiencies through accessible
visual representations rather than needing to understand the underlying technical architecture.

The customer environment provides visibility into proposed improvements, implementation progress,
and measured results.

## Service Offerings

**Optum Solo:** Optum Audit for a single person. The same per-person analysis of one individual's
software, subscriptions, and workflows, delivered as tailored recommendations on what to cut, combine,
and connect. A custom-built frontend\* is available as an option, at a significantly higher fee.

**Optum Teams:** Analysis and optimization for a specific team, department, or business area.

**Optum Overhaul:** A broader company-wide modernization and implementation engagement.

**Optum Audit:** A non-development engagement focused on analyzing software expenditure, workflow
inefficiencies, and opportunities to consolidate, replace, or simplify existing systems.

These offerings allow businesses to start with a narrowly defined problem and expand as the value
becomes clear. Pricing is proportional to the complexity of the software involved and the size of
the company.

## What Makes Optum Different?

Most organizations have to assemble several different products, vendors, and consultancies to cover
the entire process.

One provider might analyze software expenditure. Another might map application dependencies. Another
might study employee workflows. Another might provide recommendations. A separate development team
may then have to interpret those recommendations and build the replacement.

Each handoff introduces additional cost, coordination, duplicated work, and opportunities for
information to be lost.

Optum brings these capabilities together through a shared understanding of the customer's business.

We don't stop at identifying what is wrong. We help determine what should change, build the necessary
systems, manage the transition, and verify whether the changes actually worked.

## Ownership and No Lock-In

The customer retains ownership and control of the custom software developed for their business,
subject to the agreed licensing and intellectual-property arrangements.

The customer can also leave at any time. Their data, the code built for them, and the audit record
can be exported as one bundle, and restored and run without Optum. Optum earns continued business by
being worth keeping, not by being hard to remove.

## The End Result

A business with less unnecessary software, fewer disconnected workflows, lower operating costs, and
systems designed around the way its employees actually work.

Instead of continually purchasing more subscriptions to solve individual problems, businesses can
consolidate their operations into a more cohesive software environment.

**Faster. Simpler. More efficient. Software built around your business.**

---

\* In development; not yet available.

¹ To cite: name the specific report and year (annual SaaS-management reports from vendors such as
Zylo, Productiv or Flexera publish license-utilization figures), or replace this with Optum's own
measured figure after the first trial.

² Pendo, product benchmarks (2024): 6.4% of features drive 80% of clicks (best in class: 15.6%).

³ Pendo, Feature Adoption Report (2019).

⁴ Jensen Harris (Microsoft), Office user-experience telemetry, Word 2003 (2006).

⁵ Userpilot product-metrics reports (2025 and later): core feature adoption averaging 24.5%, median
16.5%; the trend from about 20% to about 6%.

*Check every figure against its original report before external use: they are quoted here from a
summary, not from the reports themselves. Not used, on purpose: the Standish Group's 2002 figure
(64% of features rarely or never used), drawn from four internal applications and widely
criticised.*

*Before external use: check the name "Optum" with a trademark attorney (it is UnitedHealth Group's
health-services brand).*
