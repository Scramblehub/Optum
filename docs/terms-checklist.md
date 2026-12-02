# Terms checklist (engagement step 0)

For each system in scope, before Optum observes it. The customer's counsel reads the system's terms
of service, licence and any order form or data processing agreement, answers the questions below,
and signs off. The answers go in the deployment file (docs/plans/ip-clean-room.md).

| Question | Feeds |
|---|---|
| May the customer's own traffic to the system be recorded (a proxy, the observer)? | `observe` |
| May the customer export its own data (API, export files) and keep the export? | `export` |
| Is automated access allowed (scripts, API calls outside the vendor's apps)? | `observe`, `probe` |
| Is reverse engineering, decompiling or studying how the service behaves forbidden? | `probe` |
| Is benchmarking or publishing comparisons forbidden? | `probe` |
| Is building a substitute or competing product forbidden, or using the service to do so? | all three |
| Is anything left unclear? Unclear counts as forbidden, or ask the vendor in writing. | all three |

Recorded per system, each `allowed`, `forbidden` or `unclear`:

```json
"systems": {
  "crm": {"terms": {"observe": "allowed", "export": "allowed", "probe": "forbidden",
                    "read_by": "counsel's name", "on": "2026-12-02"}}
}
```

What enforces them:
- `optum terms deployment.json` lists each system's answers and exits 1 while one has none recorded.
- `optum infer --deployment`, `optum model` and `optum plan` learn nothing from a system whose
  `observe` isn't `allowed`: forbidden, unclear, no terms recorded, or a system recorded that the
  deployment doesn't list (fail closed). The model's `terms` section names the systems withheld and
  those with no terms recorded. `optum access-plan` grants no place to observe any of them.
- Probing a system (`optum replay`, drills against a vendor) needs `probe: allowed`; until the probe
  tools read it, that is the operator's check.
