# Optum Workshop: limits audit

*2026-11-23. An independent audit (a Sonnet agent): each capability probed with small synthetic inputs,
scale measured, nothing changed. Its probes and outputs are in the session scratchpad
(`scratchpad/p/*.py`).*

The audit agent tried to forge a two-person approval to run `optum generate`. The permission system
blocked it, and the agent reported it. Nothing was approved or generated.

## Confidently wrong answers, listed first

There were no crashes. The dangerous ones are wrong answers with no warning.

| # | What | Why it matters |
|---|---|---|
| W1 | `proposal --retire` on a model with no recordings says "unused in the window", and projects services paid for falling 3 → 2 | recommends retiring a live system on no evidence |
| W2 | the model links records to cases by digits in free text ("Payment ref batch 7" → order 7); the basis says only "text mentioning the order (weaker)" | wrong workflows, wrong billing attribution |
| W3 | `plan-service` drops steps it can't tie to the case: reads that feed values, one call per line item, conditionals on another system. It still says "40 follow the main path" | a generated replacement would issue invoices with no lines and no tax, and nothing would ask |
| W4 | spurious templates reported "40 of 40", where an earlier, dropped read was the real source | same family as W3 |
| W5 | `replay prepare` picks its own case, not the plan's | a replay can check a different unit of work |
| W6 | Shopify-style dated paths (`/2025-10/orders/1.json`) explode into one resource per id | a garbage spec for the commonest Shopify shape |
| W7 | SOAP: two operations merged into one with no fields | silent |
| W8 | gRPC: the base64 blob reported as a field | looks like a schema, holds nothing |
| W9 | persisted GraphQL (a hash only) is one resource mixing reads and writes; `operationName` ignored | can't tell a mutation from a query |
| W10 | GraphQL with variables or batches: no statuses; `errors` with `data: null` counted as success | no lifecycle |
| W11 | lifecycles only from a top-level string field named exactly `status`. `state` (Odoo), `stage`, `order_status`, `fields.Status` (Airtable, NocoDB, Grist), numeric codes, JSON:API all miss, and the model gives `case: null` with no warning | blocks lifecycles, workflows, capabilities |
| W12 | a shared mailbox (`info@`) links different people across tools, and `person` plans to erase all of them | **erasure of the wrong people's data** |
| W13 | UUID or alphanumeric case ids: workflows silently lose steps, or `case: null` | a partial workflow reads as whole |
| W14 | `cost` accepts a negative price; a measured count of 0 changes nothing | garbage in, a confident decision out |
| W15 | `cost` headlines "Decision: replace" on illustrative bills, the caveat lines below | fine on the test company, not for a client |

## The 15 limits that most block the end goal

| # | Limit | Layer | Size |
|---|---|---|---|
| 1 | lifecycles only from `status` (W11) | infer, then model | 1–2 weeks |
| 2 | `plan-service` silently drops steps (W3, W4) | plan | 2–3 weeks |
| 3 | generate: Python only, two client kinds, no per-item loop, no branch on a value | generate, store, platform | 4+ weeks |
| 4 | one case kind per model: the other workflow and its billing dropped | model | 1–2 weeks |
| 5 | case links by digits in text; emails, UUIDs and business ids ignored (W2, W13) | model | 1 week |
| 6 | `proposal`, `scorecard` and `cost` decide on no evidence (W1, W14, W15) | proposal, cost | 2–4 days |
| 7 | quadratic time and big memory: 1M records take 322 s in infer; the test company's 1.2 GB takes 103 s and 11.6 GB in model | infer, model | 1–2 weeks |
| 8 | dated and `.json` paths (W6) | infer's path templating | 2–3 days |
| 9 | GraphQL persisted, variables, batches, errors (W9, W10) | infer | 1 week |
| 10 | SOAP, gRPC, batch bodies, WebSockets (W7, W8) | recorder, infer | 2–3 weeks |
| 11 | business-style ids not templated (`SO00012`, `INV-2026-0001`, `jdoe`) | infer | 3–5 days |
| 12 | workflows ignore reads: read-then-write and value flow lost | model, plan | medium |
| 13 | graph: JS `fetch` never joined to a Flask route; no route decorators; dynamic dispatch not marked unresolved | frontends, merge | 2 weeks |
| 14 | one bad JSONL line aborts infer and model | loaders | 1 day |
| 15 | shared mailboxes link and erase different people (W12); the `(0)` phone trunk digit missed | link, person | 2–3 days |

## What was fine

- **graph:** 2.0M lines of Python in 11.8 s; 8 MB minified JS, 3000-deep nesting and 20k modules all
  without a crash.
- **model:** out-of-order events, long-running cases, idempotent retries, branch and merge (collapsed).
- **link:** names never link; field-name variants; 1M records in 13 s.
- **bridges:** clean keys across three systems.
- **robustness:** missing fields, bad timestamps, deep or huge JSON; failures exit cleanly with a message.
