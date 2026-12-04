# Optum PR Review: Older PRs #164–174

## Scope

A focused second-pass review of PRs #164–174, checking the current default-branch implementations for glaring correctness, policy-enforcement, financial-accuracy, and integrity issues.

This was a source-level review. The repository was not built and the findings were not independently reproduced through runtime tests.

## High-priority findings

### 1. PR #174 — Missing terms can silently permit observation

**Severity:** P1 — Policy enforcement  
**Location:** [`Core/src/infer.cpp:1314`](https://github.com/Scramblehub/Optum/blob/main/Core/src/infer.cpp#L1314)

The recording filter removes a system only when:

```cpp
terms_for(opts.deployment, it->first, "observe") == "forbidden"
```

However, `terms_for()` returns `"not recorded"` when the system has no terms object. That means a system with no recorded terms is not withheld.

This conflicts with the stated policy that unclear or unrecorded terms must not permit observation. The `terms` command can report missing terms and exit nonzero, but `infer` can still proceed.

**Recommended fix:** Require an explicit `"allowed"` result. Anything else—missing, malformed, forbidden, or unclear—must withhold the system. Apply the same rule consistently in `model` and `plan`.

### 2. PR #169 — Idempotency leases have no fencing

**Severity:** P1 — Duplicate execution  
**Locations:**
- [`Core/platform/js/optum_platform.js:100`](https://github.com/Scramblehub/Optum/blob/main/Core/platform/js/optum_platform.js#L100)
- [`Core/platform/js/optum_platform.js:150`](https://github.com/Scramblehub/Optum/blob/main/Core/platform/js/optum_platform.js#L150)

A claim can be taken over after 120 seconds, but the original worker is never invalidated.

A possible sequence:

1. Worker A claims a key and starts processing.
2. A takes longer than 120 seconds.
3. Worker B takes over the stale claim.
4. Both workers continue processing.
5. Worker A can still call `finish()` and mark the shared key complete.

Worse, A's `release()` can delete B's newer claim because it only checks the key and `state = 'started'`.

**Recommended fix:** Give every claim a generation/fencing token. `finish()` and `release()` must update only when the stored token matches the caller's token. Ideally, downstream writes should also reject stale generations.

This is a real duplicate-side-effect risk, not merely an audit inconsistency.

### 3. PR #172 — Audit savings can be double-counted

**Severity:** P1 — Financial accuracy  
**Locations:**
- [`Core/src/audit_report.cpp:49`](https://github.com/Scramblehub/Optum/blob/main/Core/src/audit_report.cpp#L49)
- [`Core/src/audit_report.cpp:63`](https://github.com/Scramblehub/Optum/blob/main/Core/src/audit_report.cpp#L63)
- [`Core/src/audit_report.cpp:88`](https://github.com/Scramblehub/Optum/blob/main/Core/src/audit_report.cpp#L88)

The report calculates savings independently across three stages:

- Right-size unused seats.
- Cancel unused tools.
- Consolidate overlapping tools.

Those stages aren't mutually exclusive.

For example, a tool with 20 paid seats and zero active users could contribute:
- All 20 seats' cost to right-sizing.
- The entire subscription cost to cancellation.

The report then adds both amounts into `potential_monthly_saving`. Consolidation can introduce another overlap because it doesn't exclude tools already counted for cancellation.

**Recommended fix:** Build a single per-tool savings ledger with mutually exclusive actions, or calculate the combined savings from a deduplicated set of costs. Don't simply add independently calculated stage totals.

This could materially inflate the headline number Optum presents to a customer.

### 4. PR #174 — Provenance doesn't actually verify generated code

**Severity:** P1 — Integrity assurance  
**Location:** [`Core/src/provenance.cpp:65`](https://github.com/Scramblehub/Optum/blob/main/Core/src/provenance.cpp#L65)

The provenance checker verifies that the plan hash in the generated source's header matches `plan.json`. It then searches for expected step-variable patterns in the source.

That does **not** establish that the actual service code implements the approved plan.

Someone could modify the generated service's behavior while leaving the header and step markers intact. Provenance could still report no finding.

It also extracts approval identities from the source header rather than independently validating the approval against the audit log.

**Recommended fix:** Verify the generated source against a reproducible generation artifact or signed build manifest. Independently validate the approval record against the audit log. A matching comment and a few matching variable names aren't sufficient integrity checks.

## Other notable issue

### 5. PR #164 — Value-flow inference can connect unrelated cases

**Severity:** P2 — Incorrect lineage  
**Location:** [`Core/src/model.cpp:844`](https://github.com/Scramblehub/Optum/blob/main/Core/src/model.cpp#L844)

The `value_flows` logic searches reads from the same client within a ten-minute window and matches distinctive values.

It does not require the read to belong to the same case as the write.

For example, a client reads customer A's record, then writes a value that happens to match customer B's record. The model can attribute that write to customer A's read.

The ten-minute matching window makes unrelated matches more likely in busy systems.

**Recommended fix:** Require case linkage or a verified record relationship before treating a value match as lineage. Otherwise, label the relationship as a weak correlation rather than a data-flow finding.

## Recommended remediation order

| Priority | PR | Issue |
|---:|---:|---|
| 1 | #174 | Fail-open terms enforcement |
| 2 | #169 | Idempotency fencing |
| 3 | #172 | Savings double-counting |
| 4 | #174 | Provenance verification |
| 5 | #164 | Cross-case value-flow inference |

## Overall assessment

I don't see a reason to broadly distrust the older PR series, but these are meaningful gaps. The terms and provenance problems are especially important because they undermine guarantees Optum explicitly claims to enforce. The idempotency issue could cause real operational damage, and the savings issue could undermine customer trust.

**Review limitation:** This was a source-level review of the current implementations. The repository was not built, and the findings were not independently reproduced through runtime tests. Treat these as code-level findings rather than claims of runtime reproduction.
