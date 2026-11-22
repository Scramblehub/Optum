# Plan: the suite as the workbench for the new frontend

*Draft of 2026-11-22, for review before anything is built. Extends [builders-suite.md](builders-suite.md):
the suite stops being only a page about what Optum learned and becomes the place where a team's new
frontend is built, compared with what it replaces, and checked live against the model.*

## What it's for

Each stage hands a person (working with the company) a replacement to put screens on. Today they get
the contract, the rules, a mock back end and a preview (the Develop workspace). What's missing:
- seeing the proposal side by side with today's way, for a demo or a decision;
- trying it on real cases before switching everyone (A/B);
- a real project to build the frontend in, with an editor they already use;
- being told, on the rendered page itself, where the frontend breaks the model's rules.

## The order (agreed 2026-11-22)

| # | Piece | Gives |
|---|---|---|
| 1 | `proposal.json` per stage, and the Compare workspace | today and the proposal side by side, with their numbers |
| 2 | A workspace per stage, and `./suite --dev` | a real frontend project, with hot reload, inside the suite's preview |
| 3 | Live checks, marked on the preview; then a language server for the editor | problems shown at the element and at the line |
| 4 | A canary step and a live A/B split | real cases on the new side, measured per side, before the switch |

## 1. The proposal and the Compare workspace

**`proposal.json`**, one per stage, written by the core from what already exists (the model, the
plan, replay, cost, before/after, `optum link`); the suite only draws it:

| Part | Today | Proposed | From |
|---|---|---|---|
| flow | the recorded process: steps, actors, systems, waits | the planned flow | the model's workflows; the plan |
| systems | tools, glue, subscriptions | services, kept tools behind adapters | the deployment; the plan |
| numbers | cases, median time per step, errors, cost a month, places a customer is kept, lines of glue | the same, from the replay or the shadow run | replay, reconcile, `optum cost`, `before_after.py` |
| agreement | | per case: agrees, differs (first difference), not covered | reconcile, replay |
| frontend shape | the actions each role takes today, and where | the screens and actions each role needs; per state, the allowed actions; dropped, kept and new | lifecycles, roles, recorded sessions |
| backend shape | | services, endpoints, stores, contracts with kept systems; what the platform adds; records moving by identity | the plan, the platform, the import |

Every number carries its basis (measured, replayed, assumption), as the cost model's do.

**The Compare workspace**: two panes, today on the left and the proposal on the right, in the
Scene's style (platforms per system; retired tools as ghosts on the right) or as Flow maps, the
camera linked between them. Between the panes, the deltas: a step gone, a hand-off removed, a wait
shortened, a copy of a customer gone; each clickable to its evidence. The frontend and backend
shapes are lists beside the panes, each item marked dropped, kept or new. It works without a server
(the data in the page), so it can be sent as a file or shown in a demo.

## 2. The workspace and the dev environment

One folder per stage, owned by the team building it:

```
work/<stage>/
  proposal.json        the proposal (generated; read-only)
  contracts/           openapi.json, types.ts (generated; read-only)
  backend/             the generated service (read-only; regenerated from the plan)
  frontend/            the team's project (theirs: Optum never writes here after the scaffold)
  checks/              the last check results (generated)
```

`./suite --dev <stage>` scaffolds `frontend/` once (Vite and TypeScript, the generated client wired
to the mock back end, plain screens per entity to replace or throw away), runs Vite's dev server,
and shows it in the suite's preview pane with hot reload. The mock back end enforces the learned
lifecycles as today. Generated files are never edited by hand: a change to them is a change to the
plan.

## 3. Live checks, on the page and in the editor

**Knowing where each element came from.** A small Vite plugin stamps each element in dev builds with
its source file and line (`data-optum-src`), as React's dev tools do. A script in the preview tags
each request with the element that sent it. Optum's JS/TS frontend already reads TypeScript, so the
static side (which component calls which endpoint, with which fields) comes from the graph.

**What's checked**, after each compile or when someone presses Check:

| Check | Caught |
|---|---|
| contract | a call to an endpoint or field the contract doesn't have; a field sent with the wrong type |
| lifecycle | a control that offers a change the lifecycle forbids in that state (the mock's 409, caught before anyone clicks) |
| coverage | an action a role needs (from the proposal's frontend shape) that no screen offers |
| states | an empty, loading or error state the screen doesn't handle (the back end's errors are known) |
| accessibility | controls without labels, contrast below the baseline, focus that can't be reached |
| identity | a screen that keys people by name instead of their identity key |

**Shown where it is.** Each finding becomes an outline and a badge on the live preview, at the
element, in the Scene's marks (red for errors, amber for warnings, never colour alone). The same
finding is a diagnostic in the editor at the file and line; clicking either jumps to the other.
Findings the element map can't place (a missing screen) are listed apart.

**The editor.** No IDE of our own: the checks run as a language server, so VS Code (and any editor
speaking LSP) shows them like a linter's. The suite keeps its light editor for quick edits, and
every mark has an "open in editor" link (`vscode://file/...:line`).

## 4. A/B: a canary between shadow and switch

The five steps gain an optional sixth, between reconcile and switch: **canary**. The recording proxy
routes a share of cases to the new side (a percentage, or named customers or staff, by their
pseudonymous tokens); everything else stays on the old side, which keeps its role as the record for
those cases. The suite shows each side's numbers live (cases, time per step, errors, agreement
where both saw a case) with the same basis rules. Fallback still moves everyone back in one step,
and a canary needs the same approvals as a switch, for its share.

A canary only makes sense where a case belongs to one side for its whole life (a sign-up, an
order); where the same record is edited from both sides, the stage's one-owner rule says no, and
the plan says why.

## For the demo

The demo company ([services-for-teams.md](services-for-teams.md)) runs through all of this: the
Compare workspace for its first team's stage, the canary with live numbers, and the frontend being
checked with marks on the page.

## Decisions for you

- **The frontend stack** for the scaffold: Vite and TypeScript with plain components (proposed),
  or a framework the company uses.
- **The editor link**: VS Code first (proposed), or a generic LSP from the start.
- **Canary shares**: a percentage of cases, named people, or both.
