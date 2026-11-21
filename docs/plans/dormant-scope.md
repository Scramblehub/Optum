# Plan: scope that wasn't active while Optum was watching

*Draft of 2026-11-21, to refine once the foundation (generation, the stages) is solid. Nothing here
is built yet.*

## The problem

Optum learns a company's systems partly by watching them: recorded traffic is evidence of what
runs, how often, and what data it moves. But a business has cycles. A three-week observation window
can miss:

- **year-end and period-end work:** closing the books, the annual accounts, stock-takes;
- **regulatory cycles:** quarterly VAT returns, annual filings, audits;
- **seasonal lines of business:** holiday peaks, summer products, back-to-school;
- **rare events:** refunds above a threshold, a supplier switch, a recall, disaster recovery.

Today "not seen in the window" is treated as close to "not used": the never-triggered abandoned-cart
flow is classed *independently removable*. For a seasonal business that is wrong in the dangerous
direction: Optum would retire, or fail to replace, something the business needs in three months.

The obvious fix (record more, for longer, everywhere) costs performance: recording overhead on
every call, storage, and analysis time. So the scope of observation has to be chosen, not widened.

## The approach

Separate *knowing that something exists and when it runs* from *watching it run*.

### 1. Untouched scope, from what exists

The **static inventory** (every flow, endpoint, scheduled job, code path and schema field the
analysis finds) minus the **observed set** (what the recordings show) is the untouched scope. Both
halves are already built (the graph and diagnose; the specs and the model), so finding it costs no
runtime overhead. Each untouched item is then classified by evidence, never assumed unused.

### 2. Cycles, from evidence already at rest

| Evidence | What it gives | Cost |
|---|---|---|
| **Schedules:** cron expressions, automation-tool schedule nodes, scheduled jobs | the period directly ("yearly, 1 January") | static, none |
| **Date logic in code:** `if month == 12`, fiscal-year settings, "last business day" helpers | the period, and which months | static, none |
| **Data at rest:** the systems' own timestamps (records created per month, invoices per quarter, the automation tool's execution history, logs) | activity over past years, read back in minutes instead of recorded for a year | one read per system |
| **The company's calendar:** a short questionnaire (fiscal year end, peak seasons, annual obligations) | what neither code nor data shows; declared evidence | a conversation |

From history, a component's activity per month shows whether it is regular, seasonal (and when),
dormant (it used to run) or never seen.

### 3. Classes for untouched scope

| Class | Means | Can it be removed? |
|---|---|---|
| seasonal | has a period: a schedule, date logic, or a pattern in history | no; replaced, and proved in its season |
| dormant | ran in the past, not recently | only with the company's confirmation |
| dead | no use anywhere in the available history, no schedule, no date logic | yes, the only removable class among the untouched |
| unknown | not enough evidence either way | no; it blocks retirement until explained |

Replaceability then carries **cycle coverage**: a conclusion about a component is never more
certain than the share of its cycle the evidence covers (the evidence model's weakest-link rule,
applied to time).

### 4. A budgeted observation plan

The scoping tool produces an observation plan rather than "record everything":

- **full recording** only for untouched and low-volume components, and for the operations a stage
  is about to replace;
- **sampling** for high-volume, well-understood traffic;
- **counts only** (no bodies) for components on a watch list, which is cheap enough to leave on
  for a full cycle;
- a **required window** per component, equal to its period, with the overhead stated up front.

The cost of observation is a number the company sees before it agrees, like every other cost.

### 5. Gates that respect cycles

- **Replaceability:** capped by cycle coverage.
- **Retire:** refused until the replacement has handled one full cycle of the component it
  replaces, or that cycle has been replayed from historical data through the what-if layer.
- **Fallback:** the old tool stays restorable (archived, not deleted) through one cycle.
- **Generation:** a plan for a seasonal flow is built from historical records and the questionnaire;
  its questions say which parts of the season were never seen.

## Testing it in the test company

Add seasonal scope to `testco/` so the tools have something real to find:

- a **monthly VAT-return flow** and a **year-end report** in the company's glue, scheduled but not
  firing during a normal business day;
- a **year of back-dated history** in the shop and accounting (orders and invoices with seasonal
  volume: a December peak), loaded as ground truth;
- an answer key: which untouched items are seasonal (and when), which dormant, which dead, and the
  observation plan the tool should propose.

Measured by: every planted seasonal item found and classed correctly; none classed removable; the
observation plan's stated overhead within a budget; and the abandoned-cart flow reclassified from
*removable* to what its evidence actually supports.

## History required, per line of business

How far back to look isn't one number: a retail line has a yearly cycle with a December peak, a
subscription line renews over its contract term, a project line follows its projects, insurance
follows its policy terms. So the history required is found **per line of business** (a group of
capabilities and the workflows behind them, from the model), and it's a long-term question:

- **Within an engagement: look back until nothing new appears.** Read history backwards in steps
  (a month, then a quarter, then a year) and count what each step adds: operations, flows, status
  changes, record types not seen yet. When a full step at least as long as the line's longest known
  cycle adds nothing, its history is enough: a saturation curve, the same idea as the plateau loop's.
  Where history ends before the curve flattens, the line is marked as not fully covered, and its
  gates stay closed for the parts history can't show.
- **The floor and the ceiling.** Legal retention (six years for UK tax records, for example) is a
  floor for what the *new* system keeps, not for what Optum must observe; the systems' own retention
  is the ceiling of what can be read back. Both are recorded with each line.
- **Across engagements: priors per kind of business.** Each engagement leaves a history profile per
  line of business (its cycles, where its curve flattened, what appeared late and how late). Over
  many engagements these become starting estimates for the next company in the same kind of
  business, refined by its own data, never replacing it. Like the plateau loop, the estimate
  improves with every engagement; unlike it, the profiles describe businesses, so they are kept
  without any company's data in them (cycles and counts only).

## Open questions

- **How much history is enough?** Per line of business, by the saturation curve above. Cycles
  longer than any system keeps (a three-year contract renewal in a company that keeps two years)
  are asked about as they come to attention: part of the consulting work, recorded as declared
  evidence (decided 2026-11-21).
- **Reading history at rest needs read access** to past records, a broader grant than reading
  recent traffic. It belongs in the access plan's phases, with its own scope and duration.
- **Sampling and the evidence model:** a sampled operation's support figures need to say they
  are sampled, so "seen in 3 of 3" isn't read as complete.
- **Who answers the questionnaire,** and how its answers are kept current as the business changes.
