# The loop back: the next round after a stage

A stage removes waste, and it can bring its own: a new service that re-reads a whole list every ten
minutes, an old one left running after a new one took over its work, or code that still writes to a
tool the stage retired. After each stage, Optum learns the company again, including the services the
stage built, and lists the next round of waste.

```sh
optum model company/ --recordings after/ --deployment deployment.json --contracts contracts/ -f json -o now.json
optum next --label "after stage 2" --model now.json --previous before.next.json [--plan p.json ...]
```

## Learning what a stage built

A built service is learnt the way any code is: from its code and its traffic. The deployment says two
things about it:

```json
"runs":  {"owned-lists": ["py:owned_lists"]},
"built": {"py:owned_lists": "stage 2 (by hand, from the learned specs)"}
```

- **`runs`** names the client that runs it, so its traffic is its own. If a client runs one component
  only, all of that client's traffic belongs to that component, even calls the code reader couldn't
  find (a call made through helper functions it can't follow). Each such operation carries the
  evidence `declared`, and the component's evidence says the reader missed the call.
- **`built`** says which stage built it. The model carries this on the component (`"built"`).
- A built service leaves `actors`, which is for what Optum doesn't analyse.

## Reads on a schedule

`optum model` now also reports `scheduled_reads`: a client that reads the same thing again and again at
a steady interval. It's either a poll, or a sweep that pages through a whole list each time.

- Reads less than a minute apart count as one sweep.
- A schedule is three or more sweeps where 3 in 4 start within a quarter of the median interval.
- Each schedule is set against the writes that reached that system in the window: the changes there
  were to notice.
- HTTP GETs only.

## The round

`optum next` reads the model and lists every finding. It copies each one from the model or from the
plan-based optimizations (`find_optimizations`, the same finder `optum proposal` uses):

| Finding | From |
|---|---|
| reads on a schedule (more reads than writes there were to notice) | the model's `scheduled_reads` |
| runs, but writes nothing (and who writes the systems it reads) | the components' recorded operations |
| code for a retired system, or still calls a retired system | the components' operations, the simplicity block's retired systems |
| a paid service nothing uses; a paid service barely used (under 20% of its kinds of record) | the simplicity block, `--contracts` usage |
| start on the event; combine search and create; a read nothing uses; the same work done more than once | `find_optimizations` over the plans and the model |

Each finding gives:
- **where it is:** built by a stage, the company's own code, or a paid service;
- **its evidence, gain and needs;**
- **its status:** some are a question for a person first, others need a replay before anyone trusts them;
- **its round,** against `--previous` (an earlier `optum next`, or a stage's proposal), matched by kind
  and subject: *new since the last round*, *still there*, or listed as *gone*.

A finding marked gone may have been removed, or may simply not appear in this window. Check the window
before counting it as removed.

Two components that only *read* the same system aren't doing the same work, so they never count as a
duplicate. The proposal and the scorecard use the same rule.

## On the test company

`python3 testco/loop_back.py` runs two rounds:
- **before stage 2:** stage 1's built services, with the leads plan;
- **after stage 2:** every built service, compared with the round before.

After stage 2 it finds:

- **New since stage 2:**
  - **The lists service re-reads every completed order in the shop every ~10 minutes:** 94 sweeps of 23
    pages, about 2,200 reads, while the shop had 14 writes. This is waste stage 2 introduced: read only
    what changed, or start on the change.
  - **Three stage-1 services run but write nothing:** the generated orders and webhook services, and the
    hand-built orders service. Every payment event goes to all four services, and only the generated
    lifecycle service writes. Before stage 2 they were "the same work, done more than once", and that
    finding is gone. The work consolidated, but the services were left running.
  - **The lists service's code still writes to the forms tool** stage 2 retired. It's the fallback's
    write-through: remove it once the fallback window closes.
- **Still there:** marketing paid for and unused, and accounting, payments, the CRM and the shop each
  used for under 20% of what they offer.
- **Gone:** the leads poll and the search-then-create, because stage 2 retired the leads script.

**A gap it showed.** The code reader doesn't follow the generated services' calls. They go through two
layers of helpers (`call_shop` → `rest_json` → `requests.request(method, url)`), so their operations
come from traffic and the deployment, marked `declared`. Following string arguments through helper
functions is a separate fix to the Python frontend.
