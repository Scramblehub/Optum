# Stripe: profile

*2026-11-23. From the Stripe round of the SaaS plateau loop ([plan](../../plans/saas-plateau.md)):
test mode, throwaway data, the real API. Terms points are for counsel to review; not legal advice.
Anything not fetched or run is marked **unverified**.*

## What Optum sees, and on which plan

| Source | Gives | Plan |
|---|---|---|
| The company's API traffic, through the egress recorder | every operation, the objects, request and response shapes, statuses the responses carry | any; test mode has the same API |
| The events API (`GET /v1/events`, `created[gte]`) | every change to every object, with the request id of the call that caused it (none when Stripe did it itself: renewals, retries, status moves) and the idempotency key | any; no extra product |
| Webhook events | the same events, pushed, as hints (at-least-once, unordered) | any |
| Response headers | `Stripe-Version`, `Request-Id`, `Stripe-Rate-Limited-Reason` on a 429 | any |

Verified in the drills: the account's current API version answered `2026-11-18.endive`; an old pin
(`2024-06-20`) is honoured; an invalid pin is a 400, never a silent fallback.

## What it can't see

- Stripe's own logic: renewals, dunning retries, tax, fraud scoring (Radar), payouts. Only their
  results, through events. Round 0: none of Stripe's 33 own writes were explained from traffic alone.
- Dashboard edits are not in the company's traffic (they go around the recorder). They are in the
  event feed with a request id that isn't the company's.
- Settings that rule behaviour: enabled payment methods (since 2026-11-18, set in the Dashboard, not the
  API), webhook endpoints, Radar rules, tax settings. Whether the API exposes each is **unverified**.
- Anything older than the event retention can only be found by listing the objects themselves.
- Live mode was never touched; its volumes, declines and disputes are not seen here.

## Exports and retention

- **Events:** the API keeps them **30 days** (verified, docs.stripe.com/api/events: "You can access
  events through the Retrieve Event API for 30 days"). A reconcile gap longer than 30 days can't be
  filled from events. Optum must reconcile at least weekly and keep its own copy.
- **Objects:** list endpoints return everything, filterable by `created`; most objects have no
  updated-since filter, which is why the event feed is the changed-since source.
- **Bulk export:** Data Pipeline (to a warehouse) and Sigma are named by Stripe's rate-limit page as the
  efficient route for full exports; Dashboard CSV exports exist. Their plan tiers and prices are
  **unverified**.
- **Read allocation (verified, docs.stripe.com/rate-limits):** reads average at most 500 per
  transaction over a rolling 30 days, with a minimum of 10,000 reads a month. A reconcile that lists
  everything can spend it: reconcile on events with `created[gte]`, not full lists.
- **Limits (verified):** 100 requests a second live, 25 in test mode; 25 per endpoint; search 20 reads a
  second; a 429 carries `Stripe-Rate-Limited-Reason`, no `Retry-After` (confirmed in the drill).

## Terms points (counsel to review)

From the Stripe Services Agreement, general terms (stripe.com/legal/ssa). The last 44,000 characters
and the DPA, Service Terms and API-key security notice were **not read**.
- 4.7 **Output Data** may be used for the company's internal business purposes only, and not made
  available to others. Optum running inside the company's own systems fits; a shared or hosted Optum
  would need a reading.
- 1.2(a)(ii), 2.4: no circumventing technical limits or accessing non-public systems; no reverse
  engineering of Stripe technology. Observing the company's own API traffic and using the public API
  and events fits; anything beyond the public API doesn't.
- 1.2(a)(v)/(viii): no acting as a pass-through agent without adding value.
- 1.7: an AI agent acting for the company: the company is solely responsible for what it does.
- 3: API keys are account credentials; the company must prevent unauthorised use. Optum should hold a
  restricted key, read-only for observing; write keys only for a kept service, set up by the customer.
- 4.4, 10.2: no export right in the general terms; keys deleted at termination; retention after
  termination not specified there (the DPA is unread). Replacing Stripe needs its own data export plan;
  card data migration between processors is **unverified** here.

## Integration grade with Optum

Target was A. Drilled 2026-11-23 against the real test-mode API (`testco/saas/stripe_kept_drills.py`,
all seven drills pass, run twice):

| Criterion | Result |
|---|---|
| 1. No lost change | 5 changes made with webhooks dropped, 5 found by a changed-since pass over `/events`; the second pass loses nothing. 6 events delivered 3 times (once reversed): stored once each, 0 taken again |
| 2. No double write | 3 sends, one `Idempotency-Key`: 1 customer, `Idempotent-Replayed: true` on the repeats; the key reused with other parameters is a 400 `idempotency_error`. Saga: 25.00 charged, 25.00 refunded and the customer deleted when a later step failed |
| 3. No double processing | the service's own writes came back as events and were skipped (2 echoes); a dashboard-side change (separate session, around the recorder) was handled, both when it changed the written field and when it changed another field after the echo slack. Stripe also puts `request.idempotency_key` on events, a stronger mark than the toolkit's |
| 4. Limits survived | a burst of 240 requests in 1.6 s: 121 real 429s (no `Retry-After`); through `call_with_backoff` 240 of 240 ended 200, none gave up, 281 429s absorbed over 14 s |
| 5. Version changes noticed | see drift below: contract diff and `version_warnings` catch response changes; all 795 drill requests pinned the version, 0 warnings. Request-side drift is not caught (gap below) |
| 6. Identity that isn't a person | **not drilled.** Restricted keys per integration exist (**unverified** here); the key is the integration's identity, rotated by the customer |
| 7. Testable | test mode and test clocks: yes; the drills are the proof |
| 8. Clean way out | **not drilled.** Objects and events export through the API; bulk via Data Pipeline/Sigma; card data is the likely cap |

**Grade: A confirmed for criteria 1 to 5 and 7. 6 and 8 rest on the vendor and the customer's set-up
and weren't drilled; criterion 5 has one gap (below).**

## API drift found

- **Round 0 (account default `2026-11-18.endive`):** the `payment_method_types` *parameter* on payment
  intents is rejected: 400 "The `payment_method_types` parameter is no longer supported" (methods are
  Dashboard settings now); invoice items take `pricing: {price}`, and `price` is an "unknown parameter".
- **Drill, old pin `2024-06-20` against current:** response contract diff: payment intent `missing:
  invoice`; invoice item `missing: plan, price, subscription, unit_amount, unit_amount_decimal`.
  `version_warnings(..., version_header="stripe-version")` flags a pin that isn't the answered version.
- **Gap:** the removed *request* parameter is not a response change: the payment intent *response*
  still carries `payment_method_types`. The toolkit's contract check is response-only, so this drift
  shows as a loud 400 at write time, not before. A request-side check (replaying recorded requests
  against a new version in test mode) would catch it earlier.
  **Built offline (2026-12-02):** `optum check-requests <tool>.spec.json --openapi <new version>.json`
  checks the body fields and query keys the company was recorded sending against the version's OpenAPI
  description: operations gone, fields not taken (`payment_method_types` here), parameters newly
  required. Exits 1 on any. A field missing from a schema that lists properties but says nothing of
  others (open by OpenAPI's default) is reported as "not listed", without failing. Replay in test mode, for values and behaviour, is still not built.
- Pinning protects: an old pin keeps the old shapes; an unknown version is refused (400).
