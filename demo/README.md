# The demo company

A made-up week at a fictional homeware shop, end to end: its recorded traffic, a model, and the
builder's suite generated from them. For opening, building on and testing Optum's outputs without
the test company, Docker, or anyone's real data. Nothing here is real: every person is invented, and
the personal values are pseudonymised by the recorder's own code with a demo key in
[make_demo.py](make_demo.py).

| | |
|---|---|
| [recordings/](recordings/) | a week of traffic across shop, payments, accounting, CRM and the payments webhook (735 records) |
| [model.json](model.json) | a hand-written stand-in for `optum model -f json` (there is no demo code to analyse): the parts the suite reads |
| [suite/](suite/) | `optum suite` over the two: open `suite/index.html`; `suite/suite.json` is its data on its own |

## Use it

```sh
open demo/suite/index.html                        # or xdg-open; no server needed
python3 demo/suite/mock_server.py                 # the mock back end on http://127.0.0.1:8099
curl -s 127.0.0.1:8099/wp-json/wc/v3/orders       # 50 orders, every state
curl -s -X PUT -d '{"status":"refunded"}' 127.0.0.1:8099/wp-json/wc/v3/orders/<a pending order's id>   # 409: never seen
```

The other commands take the recordings as well, e.g. `optum infer demo/recordings -o spec/`.

## What's in the week

Every part of the suite has something to show:

- **Orders** go pending → processing → completed. Some are put on hold and released, some refunded,
  some cancelled by staff, some fail on a declined card. The week ends with some still pending or
  waiting to be packed, so the mock has live orders as well as settled ones.
- **Errors:** an order with a product that doesn't exist (400), a declined card (402), a lookup of an
  order that doesn't exist (404), a CRM contact that already exists (409).
- **Callers:** the storefront, staff portal, warehouse app, nightly sync, Stripe's webhook, and one
  person's own laptop, shown as a keyed token (`machine-…`), as the recorder labels any caller that
  isn't a service.
- **Never used:** an abandoned-basket email, and a seasonal December flow a November week can't show.

## Regenerate it

```sh
python3 demo/make_demo.py --optum build/release/Core/optum
```

The week is seeded, so the output is the same every time. The `demo_current` test regenerates it
and fails if the saved copy differs, for example after a change to `optum suite`. Then rerun the
line above and commit the result.
