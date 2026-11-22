# Service plan: replacing `py:leads_sync`

From 38 forms records in the recordings; 38 follow the main path. Nothing here is invented: every source below is evidence, with how many cases support it, and every gap is a question.

**Case kind.** forms records: the target reads forms records (GET /api/v2/tables/{}/records) and the values of 38 of the 38 it read turn up in its later calls.

**Trigger.** Old: not in the code (started by a person or a scheduler outside it). It found its work by reading `GET /api/v2/tables/{}/records` (forms, 4 times, about 225.0 s apart).

## Steps

### 1. GET /api/v1/Contact (crm, read)

| Field | Comes from | Seen in |
|---|---|---|
| `query.maxSize` | constant `"1"` | 38 of 38 records |
| `query.select` | constant `"id"` | 38 of 38 records |
| `query.where[0].attribute` | constant `"emailAddress"` | 38 of 38 records |
| `query.where[0].type` | constant `"equals"` | 38 of 38 records |
| `query.where[0].value` | copy of `record.email` | 38 of 38 records |

### 2. POST /api/v1/Contact (crm, write)

Only if step 1 found nothing (made in 18 records where step 1 found nothing; skipped in 20 where it found something).

| Field | Comes from | Seen in |
|---|---|---|
| `body.description` | pattern `Signed up through the website form (heard via {record.how_did_you_hear})` | 18 of 18 records |
| `body.emailAddress` | copy of `record.email` | 18 of 18 records |
| `body.firstName` | copy of `record.first_name` | 18 of 18 records |
| `body.lastName` | copy of `record.last_name` | 18 of 18 records |
| `headers.x-skip-duplicate-check` | constant `"true"` | 18 of 18 records |

### 3. POST /api/docs/{}/tables/Leads/records (sheets, write)

| Field | Comes from | Seen in |
|---|---|---|
| `body.records[0].fields.email` | copy of `record.email` | 38 of 38 records |
| `body.records[0].fields.first_name` | copy of `record.first_name` | 38 of 38 records |
| `body.records[0].fields.last_name` | copy of `record.last_name` | 38 of 38 records |
| `body.records[0].fields.response_id` | copy of `record.Id` | 38 of 38 records |
| `body.records[0].fields.source` | copy of `record.how_did_you_hear` | 38 of 38 records |
| `path.p1` | constant `"eEKiDdnBVq1Py86C9rt6RP"` | 38 of 38 records |

## Platform standards

- step 2 (POST /api/v1/Contact): a transaction and an audit entry; idempotent under the trigger's key; one per record by body.emailAddress (the old component checks first with step 1)
- step 3 (POST /api/docs/{}/tables/Leads/records): a transaction and an audit entry; idempotent under the trigger's key; one per record by body.records[0].fields.response_id (check first)

## Questions for a person

- **path: GET /api/v1/Contact → POST /api/docs/{}/tables/Leads/records:** In all 20 records on this path, step 1 (GET /api/v1/Contact) found something and step 2 (POST /api/v1/Contact) was not made; in all 18 where it found nothing, it was. The plan makes those steps only when the read before them finds nothing: is that the rule?
- **trigger:** how should the replacement start? The old one: not in the code (started by a person or a scheduler outside it); it read GET /api/v2/tables/{}/records 4 times and handled the records it found new. Poll the same collection (how often, and from which record on), or start on an event the recordings don't show?

two people approve a plan before code is generated from it (docs/plans/generator.md).
