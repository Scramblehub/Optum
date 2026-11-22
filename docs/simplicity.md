# Simplicity, before and after

Every engagement reports how much simpler the company got ([concept](../Optum-concept.md), section
3.4), and the v0.3 gate asks for the numbers per stage: services paid for, places a customer is
kept, lines of glue ([roadmap](ROADMAP.md)). `optum model` computes them from the same evidence as
the rest of the model, and `--compare` sets two models side by side, so a stage can be reported as
"before N, after M".

```sh
optum model testco/company --adapter "python3 Core/adapters/n8n/optum_n8n.py" \
  --recordings testco/recordings --n8n testco/company/n8n --deployment testco/deployment.json \
  -f json -o before.json
# ... the stage runs; later, the same command on the code and recordings after it ...
optum model --compare before.json after.json            # -f json for agents; --force, see below
```

The model's `simplicity` block holds one entry per figure (`figures`: name, value, unit, its
evidence kinds, the inputs it rests on by content hash) and a block per figure with the details and
the rule it was counted by. `optum model --check model.json` lists a figure as stale when one of its
inputs changed, as it does for the components.

## The figures

Three kinds of evidence, as in the rest of the model: **declared** (the deployment file says so),
**observed** (the recordings show it) and **static** (the company's code shows it). A figure lists
every kind it needed.

### Services paid for (declared, observed)

The systems the deployment declares with `"subscription": true`. A cancelled one stays in the file
with `"retired": "<date>"` (or `true` if the date isn't known): it is no longer counted, and the
models before and after a stage still declare the same systems. A system without the field is not
a subscription (the company's own containers). A deployment that declares no subscription at all
gives no number, not 0.

Each paid system is **used** if, in the recorded window, anything other than Optum's own harness
called it, or it called another system itself: the proxy records the calling container as the
client, so n8n's flows show up as calls made by `automation`. A paid system with neither is listed
apart as **paid for but unused**, with the reason: no recorded calls at all (not used, or not behind
the recording proxy: the recordings can't tell which), or only the harness called it. A retired
system that was still used in the window is flagged, and so is a system called in the window that
the deployment doesn't declare.

### Places a customer is kept (observed)

From the recordings only. A person is an email value, followed across systems by its pseudonymised
token: the recorder gives the same email the same token in every tool, so the same person in the
shop and the CRM has the same token in both.

- **Which values count:** an email-shaped string (`local@domain.tld`) in a field whose name, letters
  and digits only, ends in `email` or `emailaddress` (`email`, `billing.email`, `receipt_email`,
  `emailAddress`). Settings named like `emailMessageMaxSize` don't count, and neither does an email
  inside free text or a list of search arguments (an Odoo domain `["email", "=", x]`).
- **Where:** in a successful (2xx) response, which shows what the system holds; or in the body of
  a successful write (POST, PUT, PATCH; for JSON-RPC only `create` and `write`), which gives the
  system the person to keep. A search, a query string or a failed call doesn't count: the person may
  not be there.
- **Harness traffic counts here,** unlike for use: what a system answers is what it holds, whoever
  asked. The block says how many people per system were seen only in harness traffic.
- **Withheld values** (`[personal]`, recorded without a key) can't be told apart: they are counted
  as unobservable, per system, never as people.
- **One identity at a time:** tokens under different keys, and values recorded before
  pseudonymisation was switched on (records with no `personal` marker), can't be matched with each
  other. The figures follow the identity with the most values; the others are listed under
  `not_linkable` with their counts, and the figures are then a lower bound.

Reported: the people seen, how many systems keep each (median, maximum, and how many people are kept
in 1, 2, ... systems), the people kept in more than one, the systems keeping anyone, and the overlap
between each pair of systems.

### Lines of glue (static; declared and observed when the rule needed them)

Glue is a component (as `optum model` finds them) that exchanges data with two or more systems:
the systems it calls, from its code or its recorded traffic; and, when it calls only one, data sent
to it, either a webhook trigger in its code (an n8n webhook node) or requests that carry data (POST,
PUT, PATCH) recorded at the system the deployment runs it in (the payments webhook, run in `hooks`).
A component that calls one system and is sent nothing (a report) is not glue.

Its lines are the non-blank, non-comment lines of its files: whole-line `#` comments, `//` comments
and `/* ... */` blocks, and in Python strings that stand as statements (docstrings). A comment
after code leaves the line code; a string that is part of code stays code. Shared code (a module
with no calls of its own, used by components) is counted when only glue uses it, and listed apart
when something else uses it too. Automation flows are counted by their nodes, as a separate figure,
never as lines.

### Integrations (declared, observed, static)

An **integration** is a (component, system) pair seen in the recorded traffic; the traffic is tied to
a component through the deployment's runs and the endpoints its code reaches, as for the rest of the
model. Pairs only the code shows (never seen in traffic) are listed apart. A **data path** is a
system a component reads (or is sent data at) to a system it writes, through that component; it is
observed when both sides were seen in the traffic. It says the component reads one and writes the
other, not that the written value came from what was read.

## Comparing two models

`--compare BEFORE AFTER` prints each figure before and after, the change and the evidence. It
refuses (exit 1; `--force` prints the figures anyway, with the problems on top) when the figures
can't be set against each other:

- one of the models has no simplicity figures (made by an older optum), or the two were made under
  different rules (`"rules"` in the block);
- only one of them read recordings;
- one side's recordings withheld every email value, so its customer figures count nobody.

It warns, on stderr and in the output, when they can be compared with care:

- both read the same recorded window (only the code or the deployment can have changed), or the
  windows overlap or are in the wrong order;
- the windows differ in length by more than 2 times (use, customers seen and integrations depend on
  how long was watched);
- the deployments declare different systems (a cancelled service should stay, as `"retired"`);
- one side leaves people out as `not_linkable` (its customer figures are a lower bound), or the share
  of withheld email values differs by more than 10 points.

## On the test company

`optum model` as above, on a copy of `testco/recordings` taken on 2026-11-21 (9,546 records in 12
files; the folder grows while the test company runs, so a later run gives other numbers). Window:
2026-11-21T02:09:27.271Z to 2026-11-22T05:06:57.901Z.

| Figure | Value | Evidence |
|---|---|---|
| services paid for | 6 | declared |
| services paid for but unused | 1 | declared, observed |
| systems keeping customers | 5 | observed |
| places a customer is kept (median) | 3 systems | observed |
| places a customer is kept (max) | 5 systems | observed |
| customers kept in more than one system | 307 people | observed |
| lines of glue | 157 | declared, observed, static |
| glue automation flow nodes | 10 | declared, observed, static |
| glue components | 6 | declared, observed, static |
| integrations | 10 pairs | declared, observed, static |
| system-to-system data paths | 4 | declared, observed, static |

- **Services:** [deployment.json](../testco/deployment.json) declares six subscriptions (the
  stand-ins for paid SaaS: shop, accounting, payments, CRM, marketing, automation; `hooks`, the
  company's own webhook container, has none). Marketing is paid for but unused: nothing called it
  and it called nothing. Automation counts as used through the 129 calls its flows made. Forms,
  sheets, the owned service and the three generated services were called but aren't declared, so
  whether they are paid for isn't known.
- **Customers:** 368 people, followed by their tokens under one key, in five systems: CRM 308, shop
  302, sheets 270, forms 132, payments 42. 61 are kept in one system, 28 in two, 187 in three, 84 in
  four, 8 in five (median 3, max 5). The largest overlaps: CRM and shop 302, CRM and sheets 269,
  sheets and shop 264. 302 of the CRM's 308 were seen only in harness traffic (loading the CRM and
  checking it), which counts, since that is what the CRM answered. Left out, and reported: 277
  withheld email values (shop 261, accounting 16) and 101 people recorded before pseudonymisation
  was on (shop 100, payments 43, accounting 8), which can't be matched with the tokens. Accounting
  holds customers (every invoice has one) but isn't among the five: in this window its customers'
  emails were only ever withheld or recorded before the key, so it can't be linked. The figures are
  a lower bound.
- **Glue:** 157 lines in four components and 10 nodes in two flows: the payments webhook 32 lines
  (it calls only the shop, but 33 requests carrying payment events were recorded at `hooks`, where
  the deployment runs it), `crm_catchup.py` 34, `crm_sync.py` 32, `nightly_sync.py` 59; the n8n
  flows "Orders to accounting" 8 nodes and "Abandoned cart reminder" 2 (a webhook trigger, then
  marketing). Not glue: `vip_report.py`, which only reads the shop. `common.py` is used by the glue
  and by the report, so it isn't counted. 26 comment and docstring lines were left out.
- **Integrations:** 10 component-system pairs in the traffic, and one only in the code (the cart
  flow to marketing, which never ran). The two CRM scripts run in the same `company` container and
  reach the same endpoints, so the CRM traffic is attributed to both, as the components' evidence
  says. Data paths seen: shop → accounting and accounting → shop (the n8n flow and the nightly
  script read the order, write the invoice, read accounting for it and complete the order), `hooks`
  → shop (the webhook), shop → CRM (the two CRM scripts); and, in the code only, `automation` →
  marketing (the cart flow).

### Before and after stage 1, on the same recordings

There is no separate recording of the company before and after a stage yet, so this example splits
the copy above at 2026-11-21T02:26:00Z: the n8n flow's last call was at 02:25:29 and the old
webhook's at 02:23:53 (each file copied in two, by the records' `"started"`). Before: the company's
code as it is, the records before the cut. After: the code without `n8n/` and `payments_webhook.js`
(stage 1's retire step archives the flows and stops the old webhook), the deployment with automation
`"retired": "2026-11-21"`, the records from the cut on.

```text
optum: WARNING: the windows differ in length by more than 2 times (before 0.267 h, after 26.7 h): use, customers seen and integrations depend on how long was watched
optum: WARNING: the after model leaves out 100 people recorded under another identity (unmarked, followed by pseudonymised:357f0e74): its customer figures are a lower bound
```

| Figure | Before | After | Change | Evidence |
|---|---|---|---|---|
| services paid for (systems) | 6 | 5 | -1 | declared |
| services paid for but unused (systems) | 2 | 1 | -1 | declared, observed |
| systems keeping customers (systems) | 3 | 5 | +2 | observed |
| places a customer is kept (median) (systems per person) | 1 | 3 | +2 | observed |
| places a customer is kept (max) (systems per person) | 3 | 5 | +2 | observed |
| customers kept in more than one system (people) | 34 | 307 | +273 | observed |
| lines of glue (lines) | 157 | 125 | -32 | declared, observed, static |
| glue automation flow nodes (nodes) | 10 | 0 | -10 | declared, observed, static |
| glue components (components) | 6 | 3 | -3 | declared, observed, static |
| integrations (component-system pairs) | 8 | 6 | -2 | declared, observed, static |
| system-to-system data paths (paths) | 3 | 1 | -2 | declared, observed, static |

What stage 1 changed shows in the declared and static figures: one subscription less (n8n), the
webhook's 32 lines and the flows' 10 nodes gone. `nightly_sync.py`'s 59 lines are still counted: it
is still in the code, though it made no call after the cut. The customer figures went up for a
reason that has nothing to do with stage 1: the CRM, the forms and the sheets were only recorded
after the cut (before it, the CRM was paid for but unused), and the 16 minutes before it were
recorded before pseudonymisation was on. That is what the warnings are for: these customer figures
come from windows too different to say what the stage did to them. A real stage's report needs a
window of similar length on each side, with the same systems behind the proxy.

## How much of each service is used

The waste that matters most is rarely a slow process. It's a service paid for in full and used for a
sliver of what it does. With `--contracts DIR`, `optum model` sets what the recordings show the
company doing against what each service says it offers:

```sh
python3 testco/fetch_contracts.py                     # each tool's published description -> testco/data/contracts/
optum model testco/company ... --deployment testco/deployment.json --contracts testco/data/contracts
```

**What a service offers** comes from the description it publishes about itself, never its code: an
OpenAPI file, a route index, a schema endpoint. One file per tool: `{"operations": [{"method",
"path"}], "resources": {"<kind>": {"fields": [...]}}}`, ids as `{}` in paths, an RPC operation as
`{"method": "rpc", "path": "rpc <model>.<method>"}`. `testco/fetch_contracts.py` writes them for the
test company:
- the shop: WooCommerce's route index;
- the CRM: EspoCRM's metadata (its business record types and their fields);
- accounting: Odoo's models and fields;
- payments: Stripe's published OpenAPI description.

**What counts as used:**
- **a kind of record:** any operation on it is called;
- **an operation:** it is called. A recorded path matches a described one when it is the same, or
  ends with it (a description written without the service's base path);
- **a field:** the company sends it in a body, or filters by it in a query. Fields only received
  don't count: a response carries every field whether anyone looks at it or not. Query keys that are
  the API's own (`per_page`, `where[0][value]`) aren't fields.

Optum's own harness is left out, as everywhere. Raw numbers, least-used service first, each with the
monthly price the deployment declares (`"monthly"`, with its `"price_basis"`), or "not declared".

**On the test company** (illustrative prices):

| Service | Kinds of record used | Operations used | Price a month |
|---|---|---|---|
| accounting | 3 of 280 (1.1%) | 6 of 2800 (0.2%) | 22 |
| payments | 1 of 78 (1.3%) | 1 of 612 (0.2%) | per transaction |
| CRM | 1 of 14 (7.1%) | 2 of 84 (2.4%) | 20 |
| shop | 3 of 16 (18.8%) | 6 of 221 (2.7%) | 25 |

Within what is used: the CRM's contacts get 9 of their 47 fields (the planted *Loyalty tier* is not
among them), the shop's orders 7 of 28, payments' charges 5 of 29.

**Limits:**
- A share says how much of what a service offers the company touches. It doesn't say what the rest is
  worth: accounting's other 277 kinds of record are mostly modules this company never installed a use
  for, but tax filing, which it does need, is a few of them. Whether the used part is cheaper in house
  is the cost case's job, and whether it can be learned at all is the replay's.
- A description may not list everything: Odoo's model list doesn't describe each model's own actions,
  so `account.move.action_post` (posting an invoice, 145 calls) is counted apart, as outside the
  description.
- Tools whose value is a general store, such as a spreadsheet, offer more than their API shows
  (formulas, charts, sharing). Their share is measured on the API alone.
- No description, no share: the stage 2 tools (`forms`, `sheets`) are listed as paid services without
  one, because they were retired before their descriptions were fetched.

## Limits

- Customers are followed by email only. A person with two emails is two people (the test company's
  Catherine Novak), and a system that keeps people without an email (a phone list) isn't seen.
- The data paths are an upper bound: reading one system and writing another through the same
  component doesn't prove the value moved.
- Lines are counted by line rules, not by parsing: a `#` or `/*` inside a string at the start of a
  line, or a docstring-like string that is really a value, can be misclassed.
- "Unused" means unused in the recorded window: a yearly job, or a tool not behind the proxy, looks
  unused in a short one.
