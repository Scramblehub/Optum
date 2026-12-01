# Plan: kept services, graded with Optum's adapter

*Draft of 2026-11-22. When a SaaS stays (payments, a regulated ledger, a tool another team uses),
Optum's owned services live beside it through an adapter, for years. The [desk
review](../notes/2026-11-22-saas-desk-review.md) graded each tool's API alone. This plan grades it
**with Optum's adapter**, says what earns each step up, and where a cap is the vendor's and can't be
engineered away. Every grade is a target until the tool's sandbox drills pass
([saas-plateau.md](saas-plateau.md)).*

## What an A means

A kept tool is an A, with Optum, when all eight hold, proven by the drills:

1. **No lost change:** every change in the tool reaches the owned service, even when webhooks are
   dropped, late or out of order.
2. **No double write:** a retried write lands once.
3. **No double processing:** a write by the owned service doesn't set off the tool's own automation a
   second time, or come back as a change to apply.
4. **Limits survived:** rate limits, cost points, concurrency and daily budgets are honoured without
   losing work.
5. **Version changes noticed:** a pinned version, and a contract check that flags a change before it
   breaks anything.
6. **An identity that isn't a person:** a dedicated integration identity, its tokens kept alive, and
   a revoked one reported.
7. **Testable:** a sandbox, or replay from recorded contracts where there isn't one.
8. **A clean way out:** the data, attachments and history can be exported.

Optum's toolkit supplies 1 to 5 and 7. 6 and 8 depend on the vendor and the customer's set-up, and
they're what caps a grade.

## The toolkit (`optum_platform.kept`)

| Piece | Gives | Criterion |
|---|---|---|
| **inbox** | webhooks as hints: deduped by event id, stored once | 1, 3 |
| **reconcile** | a "changed since" pass per resource, on a cursor, with an overlap window for sources that are only eventually consistent; webhooks just bring it forward | 1 |
| **idempotent writes** | the platform's claims, plus the vendor's own key or an external-id upsert where it has one | 2 |
| **echo marks** | the owned service's own writes remembered (record, fingerprint), so their echoes are skipped | 3 |
| **calls with backoff** | 429 and 503 retried by Retry-After, rate headers and cost points, with jitter and a ceiling | 4 |
| **daily budget** | a persisted call count per day; refuses past it and says so | 4 |
| **sagas** | a multi-object change as steps with compensations; a failure undoes what was done, audited | 2 |
| **contract check** | a response against the recorded contract: missing fields, changed types, new statuses; `Sunset` and `Deprecation` headers; a version other than the pinned one (Shopify's silent fallback) | 5 |

Drilled on the test company's stand-ins first (the shop, the CRM, accounting), then on each vendor's
sandbox.

## The grades

| Tool | Alone | With Optum (target) | What lifts it | What caps it |
|---|---|---|---|---|
| Stripe | A | **A** | the toolkit adds nothing it lacks; the drills confirm it | none |
| Salesforce | B+ | **A** | reconcile over change data capture (replay) and `SystemModstamp`; external-id upserts; a bypass setting for automations on the integration user (proposed config, the customer applies it); a planner for the daily API allocation | the allocation itself, sized per edition |
| Shopify | B+ | **A** | reconcile (webhooks unordered and droppable); cost-aware backoff; version pinning that catches the silent fallback | none, beyond plan limits |
| Microsoft 365 / Dynamics | B | **A-** | subscription renewal; delta-query reconcile; throttling backoff | the number of API surfaces, and retirements: more contract checks |
| Google Workspace | B | **A-** | sync tokens kept, and a full resync when one expires (410); push channels renewed | restricted scopes need Google's security assessment |
| Zendesk | B | **A** | incremental-export reconcile; webhook deactivation watched; a tag marks the owned service's writes so triggers skip them | sandbox only on higher plans: replay from contracts below that |
| DocuSign | B | **A-** | Connect events as hints, envelope-list reconcile, JWT service identity | per-plan API quotas |
| ServiceNow | B- | **A-** | the instance is the customer's: outbound REST and an integration-user condition on business rules, proposed as config | schemas differ per instance: contracts per customer |
| HubSpot | B- | **B+** | search-based reconcile with an overlap window (search is eventually consistent); a source filter in workflows | burst limits; workflows can't be bypassed everywhere |
| Jira | B- | **B+** | JQL "updated" reconcile; renewing dynamic webhooks | the platform migration (Connect to Forge) in progress |
| NetSuite | C+ | **B+** | no webhooks, so reconcile on `lastModifiedDate` via SuiteQL is the source of truth; concurrency-aware backoff; user-event scripts skip the integration's context (a script change the customer applies) | concurrency per licence; SOAP retirement |
| QuickBooks Online | C+ | **B** | change-feed reconcile at least weekly (its 30-day window); `SyncToken` conflicts handled; token refresh kept alive | tokens belong to the person who connected it: a dedicated integration user, set up by the customer; 500 calls a minute |
| Xero | C+ | **B** | daily budget planning; `If-Modified-Since` reconcile; batching | 5,000 calls a day per company: a hard ceiling |
| Slack | C+ | **B** (notifications) | Events API as hints; backoff | not a system to sync with |
| Zapier / Make | C | replace | | no durable contract to build on |
| CAD (Autodesk, Onshape) | C | B- (Onshape) | webhooks and document versions | proprietary formats; design intent doesn't export |

So the big names reach A with Optum: Stripe, Salesforce, Shopify and Zendesk. Microsoft, Google,
DocuSign and ServiceNow reach A-. HubSpot, Jira and NetSuite reach B+. QuickBooks and Xero stop at B,
because their caps are the vendor's.

## Status

**The toolkit is built** (`Core/platform/python/optum_platform/kept.py`). Its pieces are proved two
ways:
- **Without a database** (`tests/tools/check_platform.py`): backoff, the limit headers, contract
  differences and version warnings.
- **On the running test company** (`testco/kept_drills.py`), with the shop as the kept SaaS, on
  throwaway orders and a scratch database. All five pass:

  | Drill | Result |
  |---|---|
  | inbox | the same event three times, handled once |
  | reconcile | three orders made with every webhook dropped, all found by the changed-since pass; a second pass loses nothing |
  | echo | the service's own write skipped as its echo, and a person's edit after it handled |
  | budget | a budget of 5: the sixth call refused, saying why |
  | saga | the third step fails, the first two undone in reverse, audited |

**Stripe, drilled on the real test-mode API** (`testco/saas/stripe_kept_drills.py`; all pass):

| Drill | Result |
|---|---|
| idempotent | 3 sends with one `Idempotency-Key`: 1 customer; the key reused with other parameters refused (400) |
| inbox | 6 events delivered 3 times, once reversed: each stored once |
| reconcile | 5 changes made with webhooks dropped, 5 found by a changed-since pass over `/events` |
| echo | own writes skipped (2 echoes); a change around the recorder handled, on the written field and on another field after the slack |
| limits | a burst of 240: 121 real 429s (no `Retry-After`); through `call_with_backoff` 240 of 240 succeeded |
| version | an old pin against current: removed and renamed response fields caught, pin mismatch warned. A removed request parameter is not caught (a gap; it fails loudly with a 400 at write time) |
| saga | payment, refund, a failing step: payment refunded, customer deleted; the refund's undo can't be done and is audited for a person |

Stripe's A is confirmed for criteria 1 to 5 and 7. Criteria 6 (identity) and 8 (way out) weren't
drilled. Profile: [stripe.md](../notes/saas-profiles/stripe.md).

**What remains for each grade:** each vendor's sandbox drills, in the SaaS plateau loop. The grades
above stay targets until those pass.

## Order

1. **The toolkit, drilled on the test company:** the shop (WooCommerce's `modified_after`), the CRM
   and accounting (this branch).
2. **Per vendor in the SaaS plateau loop:** each tool's sandbox drills, starting with Stripe and
   Salesforce, then Shopify and Zendesk. A grade is confirmed when every drill passes.
