# Plan: Optum Suite, the workbench for the new frontend

*Draft of 2026-11-21, revised the same day after an independent critique. For review before anything
is built. Extends [builders-suite.md](builders-suite.md): the Suite stops being only a page about what
Optum learned and becomes the place where a team's new frontend is built, compared with what it
replaces, and checked live against the model.*

## What it's for

Each stage hands a person (working with the company) a replacement to put screens on. **Optum
proposes the frontend's architecture; developers build the frontend.** Optum writes no screens and
no components. It gives developers what they need to build them, and checks what they build against
what it learned. Today they get
the contract, the rules, a mock back end and a preview (the Develop workspace). What's missing:
- seeing the proposal side by side with today's way, for a demo or a decision;
- trying it on real cases before switching everyone (A/B);
- a real project to build the frontend in, with an editor they already use;
- being told, on the rendered page itself, where the frontend breaks the model's rules.

## Two sides, two models, one process

Once a stack reaches the dev environment, the work splits in two: **Optum Workshop**, the back-end
process, and **Optum Suite**, the frontend workbench, under the one name Optum. Each side has its own model, its
own tools and its own permissions. They meet only at a set of versioned, read-only hand-off files.

| | Optum Workshop: the back end | Optum Suite: the frontend |
|---|---|---|
| **what it is** | learning, generation, the gate, the polish session ([polish-layer.md](polish-layer.md)) | the Suite: the workbench, its checks and previews (this plan) |
| **its model** | the polish model, over `optum mcp` on the stack | the Suite's model, used only to help build the frontend |
| **its decision point** | the back-end proposal: the services, flows and data layout (Optum's evidence), then the polish | the frontend proposal: architecture, organisation and hierarchical layers, made on this side from the hand-off files; a separate decision from the back end's |
| **what the model does** | improves the generated stack (naming, organisation, small fixes) with the Optum engineer and the customer's lead | suggests only: the frontend's architecture, its organisation and layers, and a process or function that would help a flow; explains a check that failed. **It writes no code** |
| **what it can see** | the stack, the plans, the specs (no recorded values) | the hand-off files and the developers' frontend project; never the stack's internals, the plans or the specs |
| **what it can write** | the polish session's branch of the stack | nothing in the developers' project: its suggestions are notes in the workspace, which developers take up or don't |
| **who works there** | the Optum project team (back-end crew), the customer's IT lead or CTO | the developers building the frontend (the customer's, or a contractor's) |

**The hand-off: the only thing that crosses.** Each file is versioned and read-only on the front-end
side:
- the contracts (`openapi.json`, `types.ts`) of the approved, polished stack;
- each stage's `proposal.json` and the frontend architecture proposal;
- the mock back end, which enforces the learned lifecycles;
- the rules the UI must respect, and the check results.

**Front end to back end: requests, never edits.** When the frontend needs something the contracts
don't offer, the request is classed as in [polish-layer.md](polish-layer.md) §4 and routed:
- **a change to an existing step:** a contract change, made by the back-end crew in the stack, which
  produces a new contract version;
- **nothing like it in the recordings:** a feature service, built by the feature team or the back-end
  crew.

The Suite shows the request, its classing and its status. The workspace keeps building against the
contract version it names until a person moves it.

**Why split them:**
- **Optum develops as two products.** The back-end process (learning, generation, the gate) and the
  suite change at their own pace, joined by a versioned interface. A change to one doesn't break the
  other, and each can be tested on its own.
- **Each model's job is small and focused.** A model sees only what its side needs, which suits small
  models and keeps their mistakes local.
- **Less to protect on each side.** Frontend developers and contractors get the hand-off files, not
  the back end. The front-end model never sees the stack's internals, and neither model sees recorded
  values or personal data.
- **Either side can be swapped.** A customer with their own frontend team can skip the Suite's model.
  A stack built another way can still hand off through the same files.

**One process all the same.** It's one engagement, with one pipeline: generate, gate, polish,
hand-off, build, verify, switch. The hand-off point is a named event in the audit chain: the polished
stack's commit and its contract version, approved. Both sides' actions go into the same chain, each
marked with its side and its model.

**For Optum's own code (later):** today the Suite is part of the core (`optum suite`, `optum serve`).
It should become its own component that reads only the hand-off files, so the split holds inside
Optum as well as at the customer. This is a refactor to plan after the trial, not now.

## The order (agreed 2026-11-21)

| # | Piece | Gives |
|---|---|---|
| 1 | `proposal.json` per stage, and the Compare workspace | today and the proposal side by side, with their numbers |
| 2 | The frontend architecture proposal, a workspace per team front end, and `./suite --dev` | the shape of the frontend, and the developers' own project running inside the Suite's preview |
| 3 | Checks marked on the preview and as editor links; a language server only if builders ask | problems shown at the element and at the line |
| 4 | A canary step, measured per side | real cases on the new side before the switch |

## 1. The proposal and the Compare workspace

**`proposal.json`**, one per stage, written by the core from what already exists: the model, the
plan, replay, cost, `optum link`, and the before and after figures. The period slicing that
`testco/before_after.py` does today moves into `optum model --compare`, so a product artifact
doesn't depend on a test script. The Suite only draws it:

| Part | Today | Proposed | From |
|---|---|---|---|
| flow | the recorded process: steps, actors (by role), systems, waits | the planned flow | the model's workflows; the plan |
| systems | tools, glue, subscriptions | services, kept tools behind adapters | the deployment; the plan |
| numbers | cases, median time per step, errors, cost a month, places a customer is kept, lines of glue | the same, from the replay or the shadow run | replay, reconcile, `optum cost`, `optum model --compare` |
| agreement | | per case: agrees, differs (first difference), not covered | reconcile, replay |
| frontend shape | the actions each role takes today, and where | the screens and actions each role needs; per state, the allowed actions; dropped, kept and new | lifecycles, roles, recorded sessions |
| backend shape | | services, endpoints, stores, contracts with kept systems; what the platform adds; records moving by identity | the plan, the platform, the import |

Every number carries its basis (measured, replayed, assumption, illustrative), as the cost model's
do.

**The Compare workspace**: two panes, today on the left and the proposal on the right, in the
Scene's style (platforms per system; retired tools as ghosts on the right) or as Flow maps, the
camera linked between them. Between the panes, the deltas: a step gone, a hand-off removed, a wait
shortened, a copy of a customer gone; each clickable to its evidence. The frontend and backend
shapes are lists beside the panes, each item marked dropped, kept or new.

**Exporting it is a separate, safer build.** Inside the company's suite, Compare shows everything the
viewer's role allows. A file meant to leave the company (for a demo, a board pack, an agency) is a
separate export:
- aggregates only: no case ids, no tokens, no per-case agreement;
- the minimum group size applied per step as well as per team, so a step done by one approver never
  shows that person's waits;
- made only under a recorded approval.

## 2. The workspace and the dev environment

**One workspace per team front end**, not per stage: customer care's screens span the lists (stage 2),
the help desk (5) and the CRM (6), and one project should cover them.

```text
work/<team-frontend>/
  workspace.json       the stages and contract versions it builds on
  proposals/           each stage's proposal.json (generated; read-only)
  contracts/           openapi.json and types.ts per service, versioned (generated; read-only)
  architecture.md      the frontend architecture proposal (generated; for developers to adopt or change)
  frontend/            the developers' project (theirs: Optum never writes here)
  checks/              the last check results, and suppressions with their reasons (theirs)
work/backends/<service>/
  generated/           a generated service before its gate and polish (read-only; regenerated from its plan)
  polished/            after the gate and the polish session: the source of truth, never regenerated over
                       (polish-layer.md)
  owned/               a hand-built service, where a plan isn't complete yet (theirs: never regenerated over)
```

A regeneration that changes a contract produces a new contract version. The workspace keeps building
against the version it names until someone moves it, and the Suite shows what changed between the
two.

**The frontend architecture proposal** (`architecture.md` and `.json` in the workspace). It's Optum
Suite's own decision point, separate from the back-end proposal: the Suite's model makes it
from the hand-off files, with Optum's figures (tasks per role, how often, the lifecycles) as its
evidence. It is **suggestive only**: architecture, organisation and hierarchical layers, and where a
process or function would help a flow. Developers adopt it, change it or ignore it; it is never code:
- **screens per role:** what each role needs to see and do, from the learned tasks, with how often
  each is used (per person as well as per team, so one heavy user doesn't set the layout);
- **per screen:** the data it shows (which contract calls), the actions offered in each state (from
  the lifecycles), and the empty, loading and error states it must handle (the back end's errors);
- **navigation:** the order people actually move between tasks today, and the hand-offs the new flow
  removes;
- **data access:** one typed client per service (the contracts), where caching is safe, what must
  never be cached (personal data on shared devices), and what needs sign-in through the company's
  identity provider;
- **rules the UI must respect:** required fields, allowed values, identity keys, accessibility
  baseline;
- **what's open:** decisions for the developers and the company (layout, brand, devices), listed.

The developers choose the stack. Optum recommends the one most developers already know: React with
TypeScript and Vite. The checks need JSX or templates to place their marks on the page (§3), and
React meets that.

`./suite --dev <team-frontend>` runs the developers' own dev server in the Suite's preview pane, with
hot reload, against the mock back end (which enforces the learned lifecycles as today). It also
generates the typed clients from the contracts (that's back-end contract, not frontend) and the
dev-build plugin for the checks. It creates no screens.
- **No downloads at the customer:** what Optum ships (the client generator, the plugin) is vendored
  with a pinned lockfile. The developers' own packages come from the customer's mirror.

## 3. Checks, on the page and in the editor

**Knowing where each element came from.**
- A dev-build plugin stamps each JSX element with its source file and line (`data-optum-src`).
- Static analysis gives each component's calls, with their endpoints and fields: Optum's JS/TS
  frontend reads TypeScript and JSX.
- At runtime, a request is tied to the element that sent it where that's direct (a click handler that
  calls the API). Across awaits, timers or shared data hooks, the tie is marked **probable**, never
  certain.
- The first version places findings by static call site only. Runtime placement comes second.

**What's checked**, after each compile or when someone presses Check, each with its tier:

| Check | Caught | Tier |
|---|---|---|
| contract | a call to an endpoint or field the contract doesn't have; a field sent with the wrong type | error |
| lifecycle | a control that offers a change never seen in that state (the mock's 409) | warning, with how many cases the lifecycle rests on: a rare but real transition may simply not have come round yet |
| coverage | an action a role needs (from the proposal) that no screen offers | warning; dormant scope is listed apart, as unknown |
| states | an empty, loading or error state the screen doesn't handle (the back end's errors are known) | warning |
| accessibility | controls without labels, contrast below the baseline, focus that can't be reached | error for labels and focus, warning for contrast |
| identity | a list or lookup keyed by a person's name where the contract offers an identity key | warning (a name shown, or a name search box, is fine and not flagged) |

**Suppressing a finding** is allowed, with a reason, kept in the workspace's `checks/` and shown in
reviews. **Before a check ships**, a test frontend in the test company is seeded with known faults
and known non-faults, and the check's precision is measured on it. A check below 90% precision stays
off by default.

**Shown where it is.** Each finding becomes an outline and a badge on the live preview, at the
element, in the Scene's marks (red for errors, amber for warnings, never colour alone). Probable
placements are dashed. Findings that can't be placed (a missing screen) are listed apart.

**The editor.** The Suite's light editor for quick edits, and every finding has an "open in editor"
link (`vscode://file/...:line`). The findings are also written as JSON for any tool to read. A
language server, in the C++ core, comes only if builders ask for diagnostics inside the editor.

## 4. Canary: a share of real cases on the new side

**Where it applies.** Only for entities where a case stays on one side for its whole life, as the
core works out per entity ([services-for-teams.md](services-for-teams.md)). The stages table in
[stages-3-7.md](stages-3-7.md) gives a first reading: new orders in the shop qualify; help desk
tickets and CRM contacts don't.

**Who routes, and where.** Not Optum. The recording proxy stays passive, and holds no routing power and
no keys. The split runs where the company already routes traffic: its gateway, load balancer or
feature-flag service.
- Optum proposes the rule: which cases, what share, how a case is assigned.
- The company's operator applies it, under the same approvals as a switch.
- Assigning by a person needs their pseudonym, so it runs in a component the company owns and holds
  the key for. The key is never in the proxy at a customer (the test company mounts it there only
  because it is the test bench).

**A fair comparison.**
- **Assignment is random by default:** a hash of the case id. Routing named customers or staff is a
  **pilot**, labelled as one, not a comparison: friendly users with simple cases flatter any new
  system.
- **Decided in advance:** before the canary starts, the plan states the minimum number of cases per
  side, the figures to compare, and the thresholds for "better", "no worse" and "stop".
- **Shown with its uncertainty:** the live view shows each side's figures with confidence intervals
  until the minimum is reached, and says so, so nobody switches on a lucky week.
- **Agreement is a shadow figure:** in a canary each case runs on one side only, so "do they agree?"
  comes from keeping the other side in shadow for the canary's cases, where it can be, not from the
  canary itself.

**Fallback** still moves everyone back in one step, without approval.

## For the demo

The demo company ([services-for-teams.md](services-for-teams.md)) runs through all of this: the
Compare workspace for its first team's stage, the canary with its numbers and their basis, and the
frontend being checked with marks on the page.

## Decisions for you

- **Decided 2026-11-22:** Optum proposes the frontend architecture and developers build it. The
  recommended stack is the most familiar one (React, TypeScript, Vite); the developers' choice wins.
- **The editor link:** `vscode://` links and findings JSON first (proposed); a language server only on
  demand.
- **Canary routing:** at the company's gateway or feature flags, applied by its operator (proposed), and
  random by case id unless a pilot is wanted.
- **The precision bar** for a check to be on by default (90% proposed).
