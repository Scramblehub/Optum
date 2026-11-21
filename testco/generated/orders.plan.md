# Service plan: replacing `n8n:orders-to-accounting`

From 25 shop orders in the recordings; 25 follow the main path. Nothing here is invented: every source below is evidence, with how many cases support it, and every gap is a question.

**Trigger.** Old: schedule. The work follows "js:payments_webhook.js: set status processing". It starts only when `order.status` is `processing` (25 of 25 orders).

## Steps

### 1. rpc account.move.search_count (accounting, read)

| Field | Comes from | Seen in |
|---|---|---|
| `args[0][0][0][0]` | constant `"ref"` | 25 of 25 orders |
| `args[0][0][0][1]` | constant `"="` | 25 of 25 orders |
| `args[0][0][0][2]` | pattern `order {order.id}` | 25 of 25 orders |

### 2. rpc res.partner.search (accounting, read)

| Field | Comes from | Seen in |
|---|---|---|
| `args[0][0][0][0]` | constant `"email"` | 25 of 25 orders |
| `args[0][0][0][1]` | constant `"="` | 25 of 25 orders |
| `args[0][0][0][2]` | copy of `order.billing.email` | 25 of 25 orders |
| `args[1].limit` | constant `1` | 25 of 25 orders |

### 3. rpc account.move.create (accounting, write)

| Field | Comes from | Seen in |
|---|---|---|
| `args[0][0].invoice_line_ids[*][0]` | constant `0` | 25 of 25 orders |
| `args[0][0].invoice_line_ids[*][1]` | constant `0` | 25 of 25 orders |
| `args[0][0].invoice_line_ids[*][2].name` | copy of `order.line_items[*].name` | 25 of 25 orders |
| `args[0][0].invoice_line_ids[*][2].price_unit` | copy of `order.line_items[*].price` | 25 of 25 orders |
| `args[0][0].invoice_line_ids[*][2].quantity` | copy of `order.line_items[*].quantity` | 25 of 25 orders |
| `args[0][0].invoice_line_ids[*][2].tax_ids[0][0]` | constant `6` | 25 of 25 orders |
| `args[0][0].invoice_line_ids[*][2].tax_ids[0][1]` | constant `0` | 25 of 25 orders |
| `args[0][0].invoice_line_ids[*][2].tax_ids[0][2][0]` | constant `3` | 25 of 25 orders |
| `args[0][0].move_type` | constant `"out_invoice"` | 25 of 25 orders |
| `args[0][0].partner_id` | lookup of `step2.result[0]` | 25 of 25 orders |
| `args[0][0].ref` | pattern `order {order.id}` | 25 of 25 orders |

### 4. rpc account.move.action_post (accounting, write)

| Field | Comes from | Seen in |
|---|---|---|
| `args[0][0][0]` | lookup of `step3.result` | 25 of 25 orders |

### 5. PUT /wp-json/wc/v3/orders/{} (status completed) (shop, write)

| Field | Comes from | Seen in |
|---|---|---|
| `body.status` | constant `"completed"` | 25 of 25 orders |
| `path.id` | copy of `order.id` | 25 of 25 orders |

## Platform standards

- step 3 (rpc account.move.create): a transaction and an audit entry; idempotent under the trigger's key; one per order by args[0][0].ref (the old component checks first with step 1)
- step 4 (rpc account.move.action_post): a transaction and an audit entry; idempotent under the trigger's key; check first before writing (the recordings show no natural key: confirm one)
- step 5 (PUT /wp-json/wc/v3/orders/{} (status completed)): a transaction and an audit entry; idempotent under the trigger's key; check first before writing (the recordings show no natural key: confirm one)

## Questions for a person

- **rpc account.move.create → args[0][0].invoice_line_ids[*][2].tax_ids[0][2][0]:** always the record id 3 in accounting: a setting? A replacement should find it by a stable key (its name or code) rather than copy an id that differs between installations
- **rpc account.move.create → args[0][0].partner_id:** it uses step2.result[0]; that lookup always found something in the recordings. When it finds nothing: create one, skip, or stop and alert?
- **trigger:** start the replacement on the event behind "js:payments_webhook.js: set status processing" (seen before this component's work in 14 orders) instead of schedule?

two people approve a plan before code is generated from it (docs/plans/generator.md).
