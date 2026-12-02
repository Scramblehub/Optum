# Plan: the polish layer, the end of Optum Workshop before Optum Suite

*Draft of 2026-11-22. Where a model, over MCP, makes a generated stack better before developers build
on it. It sits in step 5 of [engagement.md](engagement.md), between `optum generate` and Optum Suite's
workbench ([workbench.md](workbench.md)).*

## Why

Optum generates a simplified stack that does what the recorded workflows did, and it can prove that.
It can't reliably do the things that make a stack pleasant to work in:
- names that match how the company talks;
- an organisation a new developer understands at a glance;
- small fixes and clearer error messages;
- the quality-of-life touches a person would ask for.

A small model, working with people, does those well. The polish layer is where that happens.

## The flow: one way, nothing back to the generator

```
Optum generates the stack
      │
      ▼
Gate checks (our tools) ── a mistake found ──► back to Optum: fix the generator or the plan, generate again
      │ all pass
      ▼
Polish: the MCP server opened on the stack; the model improves it, with the person or people
      │ approved
      ▼
The Suite: developers build the frontend on the polished stack
      │
      └── a feature no recorded workflow has ──► a feature service, to the feature team or the project's back-end crew
```

**Nothing the model changes goes back to Optum's generator.** Small improvements would be lost the
next time Optum generated over them. So generation is done when the polish starts:
- **From the gate onward, the polished stack is the source of truth.** It belongs to the customer's
  repository like any other code.
- **Optum still reads it:** later loop-back rounds (`optum next`) learn the polished stack as code,
  as they would any code. A finding there becomes a change made in the stack, by people or a later
  polish session, never a regeneration over it.
- **The only way back to Optum's generator is the gate:** an obvious mistake found *before* the
  polish starts. At that point there's nothing to lose by regenerating.
- **Or a whole second round** ([engagement.md](engagement.md) §11, an added fee): the delivered
  product goes in at the beginning as the company's software. The result is a new version that goes
  through its own gate and polish, never an overwrite of the old one.

## 0. Before generation: the Workshop's set-up session

The Workshop has an MCP session of its own *before* anything is generated, separate from the polish
session after it. Its tools shape how the workflows are seen:
- `bridge`, `join`, `divide` and `merge`, each writing a proposed edit to the company answers file,
  citing the interview answer it comes from;
- `preview`, the edit's effect on the recordings ([answers.md](../answers.md)).

The same edits are marked by hand on the processed Q&A in the set-up stage. A person confirms each
one, and only confirmed edits shape the plans and the generated stack. Edits belong here, not in the
polish session, because they change what's generated.

## 1. The gate: our checks, before any model sees it

Automated, deterministic, and all ours. A failure sends the stack back to Optum with the failure
named. The fix goes into the generator, the function store or the plan, never patched by hand in the
output.

| Check | What fails it | Exists |
|---|---|---|
| every plan step implemented | a step with no code, or code for no step | `optum generate`'s plan comments; a checker to build |
| the platform standards present | a write outside a transaction; no idempotency claim; no audit; a migration without a way down | the drills, partly; a static check to build |
| the contracts | an operation the old glue never called; a field the contract doesn't have | the stage's contract check |
| replay | any recorded case that doesn't agree | `optum replay` |
| no secrets, no personal data in code or fixtures | a key, a token, an email in the source | the recorder's detectors, reused |
| the hooks present | a service without health, metrics or security events | `optum gate` (the generator emits them) |
| the code reader can follow it | calls Optum's own frontend can't resolve (found by the loop back: the generated helpers) | to fix in the generator or the Python frontend |
| lint and types | anything the language's standard tools flag | wired into the gate |

The gate's result is recorded in the audit chain (what was checked, against which commit) and
travels with the stack.

## 2. Polish: the model and people, over MCP

When the gate passes, Optum opens an MCP server on the stack (`optum mcp`, to build). The people in
the session:
- **from Optum:** an engineer on the project team;
- **from the customer:** their IT lead or CTO, or someone they name.

Each connects with their own MCP client, and both see the same session.

**What the model improves:**
- **Naming:** services, modules, functions, fields and messages, in the company's own words. It uses
  the interviews (the company answers file), the tools' own labels, and what the team calls things.
- **Organisation:** modules and folders a new developer can follow, shared code pulled together, and
  the README and runbooks laid out to match.
- **Small fixes:** clearer errors, edge cases the gate didn't cover, tidier queries.
- **Quality of life:** better logs and messages, sensible defaults, comments where the why isn't
  obvious, examples in the docs.

**How it works on a change:** the model makes it, tests it, and shows it. The people approve,
change or reject it. The MCP server gives the model:
- **read:** the stack, the plans, the contracts, the specs (operations and fields, never recorded
  values), the proposal, and the gate's results;
- **test:**
  - the stack's tests and the replay;
  - the contract check and the platform drills;
  - a **structure check:** Optum compares the stack's graph before and after the change. A rename or
    a move must leave the graph the same apart from names and places. Anything more is shown as a
    behaviour change, and needs the replay to agree before it can be approved;
- **write:** only to the session's working branch of the stack. No production, no live systems, no
  credentials.

**What the model never does:**
- **change the access policy or any security setting:** the customer's ([access-and-permissions.md](access-and-permissions.md));
- **touch regulated logic** without the replay and two approvals, as for a stage;
- **see recordings with values, or personal data;**
- **approve its own changes:** a person approves every one.

**Everything is in the audit chain:**
- each change: who asked, the model and version, what was tested, and the results;
- each approval: by whom.

The session ends with a summary of what changed and why, kept with the stack.

**Where the model runs is the customer's choice,** like everything else that touches their code: a
model service under their data terms, or one hosted in their own environment.

## 3. Into Optum Suite

The approved, polished stack is handed off to Optum Suite: its contracts, proposals and mock
back end, as versioned read-only files. The Suite has its own, separate model for frontend work,
which never sees the stack's internals ([workbench.md](workbench.md), "Two sides"). The polished stack
is what developers see in the Suite. The workbench's checks (the
frontend against the back end's contracts and flows) run against the polished stack, with its
names. From here, changes go through the customer's normal review, and the stack is theirs.

## 4. Features no recorded workflow has

Optum builds from evidence: what the recorded workflows did. A feature the customer asks for that no
workflow has ever done (a new report, a new approval step, a self-service page) has no evidence to
generate from. So it isn't forced into the generated stack:
- **It becomes a feature service,** attached to the stack through the same contracts and the identity
  registry, on the same platform standards.
- **It's built by people:** the feature team, or the back-end crew on the project team at Optum.
- **It's checked by the same gate** (standards, hooks, no secrets, lint), and it can have its own
  polish session.
- **It's tracked apart in the proposal and the scorecard,** so the like-for-like numbers stay
  like-for-like.
- **It's priced as an attached service** ([engagement.md](engagement.md) §12).

How a request is classed: if the change is to an existing step (a field, an order, a rule), it's a
polish or preference change ([engagement.md](engagement.md) §9). If nothing in the recordings does
anything like it, it's a feature service. The classing is shown to the customer with its evidence
(the workflows searched), not decided silently.

## What to build

| Piece | Notes |
|---|---|
| the gate as one command (`optum gate`) | strings the existing checks together; adds the missing ones above. **Built (2026-12-02):** plan, contracts (writes), standards (claim, audit, transactions, migrations' way down), secrets and personal data, security, syntax, provenance, replay (from its report); hooks reported as not run until they're built; lint and the code reader's check still to add. `optum mcp polish`'s `gate` runs it |
| the structure check | graph before and after, equal apart from names and places; built on `optum graph` and `optum score`. **Built (2026-12-02):** `optum structure BEFORE AFTER` (folders or graph JSON), own functions known by their shape four deep, what's outside the code by identity, modules and imports as places; renames and moves listed, a behaviour change with what's no longer or newly reached. `optum mcp polish` has it as `structure` (the session's start against now) |
| `optum mcp` | the read, test and write tools above, scoped to one stack and one working branch, every call audited; in the C++ core like the rest of the analysis. Built: `optum mcp setup` and `optum mcp polish` (files, read, gate, test, write to the working branch with its reason and the service's polish.jsonl, changes). Not yet: the replay and drills as tools, the regulated-logic rule (two approvals) |
| a polish session summary | what changed, why, and its tests, kept with the stack. **Built (2026-12-02):** `optum mcp polish`'s `summary` writes POLISH-SUMMARY.md (each change and why, the gate, the structure check) and commits it to the working branch |
| the feature-service template | the platform standards and hooks, for services built by people. **Built (2026-12-02):** `optum feature-service NAME --language python|js --why ... --system S=ENV -o DIR` (service with claim, transaction, audit and the generated services' hooks; migrations up and down; feature.json; README); `optum gate` checks it, the plan's checks not run |
| classing a request | existing step, or no evidence: searched across the workflows. **Built (2026-12-02):** `optum class-request TEXT --model M --service S...`: two words or more in common with a step, a change to it; one, unclear (a person decides); none, a feature service; the closest steps and every workflow searched shown |

## Decisions for you

- **Who may approve polish changes:** the Optum engineer and the customer's lead together, or the
  customer's lead alone?
- **The gate's strictness:** is lint or types a hard failure (back to Optum), or a warning the polish
  session fixes?
- **Where the feature team sits:** a separate team, or the project's back-end crew by default?
