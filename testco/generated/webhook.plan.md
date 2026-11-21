# Service plan: replacing `js:payments_webhook.js`

From 33 shop orders in the recordings; 33 follow the main path. Nothing here is invented: every source below is evidence, with how many cases support it, and every gap is a question.

**Trigger.** Old: not in the code (started by a person or a scheduler outside it). The work follows "driver: send to stripe-events". It starts only when `order.status` is `pending` (33 of 33 orders).

## Steps

### 1. PUT /wp-json/wc/v3/orders/{} (status processing) (shop, write)

| Field | Comes from | Seen in |
|---|---|---|
| `body.set_paid` | constant `true` | 33 of 33 orders |
| `body.status` | constant `"processing"` | 33 of 33 orders |
| `body.transaction_id` | copy of `event.data.object.id` | 33 of 33 orders |
| `path.id` | copy of `event.data.object.metadata.order_id` | 33 of 33 orders |

## Platform standards

- step 1 (PUT /wp-json/wc/v3/orders/{} (status processing)): a transaction and an audit entry; idempotent under the trigger's key; check first before writing (the recordings show no natural key: confirm one)

## Questions for a person

- **trigger:** start the replacement on the event behind "driver: send to stripe-events" (seen before this component's work in 25 orders) instead of not in the code (started by a person or a scheduler outside it)?

two people approve a plan before code is generated from it (docs/plans/generator.md).
