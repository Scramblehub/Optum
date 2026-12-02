# The scorecard

Every number Optum produces, in one place, each with its basis, its source and which way is better,
and how it moved since the last scorecard.

```sh
optum scorecard --label "after stage 2" --model model.json --link link.json --cost cost.json \
  --replay leads.replay.json --proposal proposal.json --score python=score.json --history scorecards.jsonl
```

Optum's numbers come from separate reports. Each is honest on its own, but spread out, nobody sees them
together or over time. The scorecard reads whichever reports it's given and computes nothing new: every
value is copied from its report, with that report's basis.

| Group | Metrics | From |
|---|---|---|
| simplicity | services paid for (and unused), places a customer is kept (from traffic), lines of glue, glue components, flow nodes, integrations, data paths | `optum model` |
| service usage | each service's share of the kinds of record it offers; services using under 20%; paid services without a published description | `optum model --contracts` |
| what could go | components by replaceability class; capabilities done more than once | `optum model` |
| workflows | cases followed (the main kind); writes not linked to a case; kinds of case followed | `optum model` |
| people | people; most and median places one person is kept (from holdings); people kept in more than one place; conflicts; link precision and recall when scored | `optum link` |
| cost | owning and the SaaS a month, the saving, break-even, all with the cost case's firmness | `optum cost` |
| agreement | each replayed service's share of cases agreeing, and its coverage | `optum replay` |
| proposal | copies that could be references, optimizations found and not yet rehearsed, warnings, the proposed figures | `optum proposal` |
| accuracy | edge precision and recall against a hand-checked graph | `optum score` |

**Trends.** With `--history FILE`, earlier scorecards (one JSON per line) are read, this one is appended
(unless `--no-record`), and each metric shows its previous value, the change, and whether that's better
or worse where the direction is plain (fewer services paid for is better; more cases agreeing is
better). A metric with no plain direction (cases followed, components by class) shows "changed".

**What the first scorecards show** (the test company, before and after stage 2): services paid for 7 → 5,
lines of glue 100 → 66, the most places one person is kept 5 → 4 (from holdings), all better. They also
show where the metrics themselves need work:
- places a customer is kept, from traffic, went 5 → 6 (worse) while the same figure from holdings went
  5 → 4 (better): the traffic figure depends on how long each window was watched;
- cases followed fell 60 → 5, only because the window after stage 2 is short and its cases are
  sign-ups, not orders.

Both are honest copies of their reports, labelled with their basis. Fixing what they measure is the
next piece of work, not the scorecard's.
