# Optum roadmap: first proof of concept

*Draft of 2026-11-18. Planned for about 16 weeks, with room to stretch to 24.*

## The order of work

1. **Break down:** turn programs into one graph of what they do, and prove the graph is right.
2. **Optimize:** find waste in the graph (dead code, duplicated logic, glue) and fix one kind
   automatically, with proof that behaviour didn't change.
3. **Unify:** apply the same machinery to a small fake company's SaaS stack and replace one flow.

Each phase ends with a gate: a result you can show someone. Don't start the next phase until the
gate passes. Missing it means the plan changes, not that you push harder.

## Decisions (made 2026-11-18)

Recorded in `docs/decisions/`:

1. **C++20 core** with CMake; dependencies pinned as git submodules in `External_Libraries/` ([0001](decisions/0001-implementation-language-cpp.md))
2. **Source code first, binaries second** ([0002](decisions/0002-source-before-binaries.md))
3. **Versioned JSON graph format**, which doubles as the language for external adapters and agents; a human-readable layer comes later ([0003](decisions/0003-json-graph-format.md))
4. **Accuracy measured on fixtures; realism from the field:** the test company mimics a real interviewed business ([0004](decisions/0004-measuring-graph-accuracy.md))

## The system graph (the IR)

Everything plugs into one graph. Version 0 needs only:

- **Nodes:** `program`, `module`, `function`, `data_type` (a record or entity), `store` (a database
  table or file), `external` (an HTTP API or SaaS endpoint), `step` (a workflow step from a
  non-code tool)
- **Edges:** `calls`, `reads`, `writes`, `defines`, `sends_to` (data leaves for an external),
  `triggers` (one step starts another)
- **On every node and edge:** where it came from (file, line or address), which frontend produced
  it, and a confidence (`exact`, `inferred`, `observed`)

The last point matters later: when we optimize or replace something, we need to know which parts
of the graph are certain.

## Frontends and the communication layer

A frontend reads one kind of artifact and writes IR.

| Frontend | Reads | Built on |
|---|---|---|
| Python | `.py` source | tree-sitter + `tree-sitter-python` |
| JavaScript / TypeScript | `.js`, `.ts` | tree-sitter grammars |
| C / C++ | source | tree-sitter grammars; libclang later if types are needed |
| SQL | schemas and queries | tree-sitter SQL grammar |
| Binary (ELF, x86-64) | compiled programs | own ELF reader plus capstone ([plan](plans/binary.md)) |
| Workflow configs | n8n / Node-RED JSON exports | hand-written: they are already graphs |
| **External protocol** | anything | any program that writes IR JSON to stdout |

The **external protocol** is the communication layer for private, proprietary or
non-compiled languages. Optum runs an adapter as a subprocess, sends it a request (`describe`,
then `extract <path>`), and reads IR back, the way LSP works for editors. Someone with a
proprietary language writes a small adapter in whatever language they like; Optum never needs
to see their compiler. Our own frontends should use the same protocol, so it gets real use from
day one.

## Phases and branches

Each line is a branch. Size is a rough guess for part-time solo work.

### Phase 0: Foundations (week 1)

| Branch | Job | Size |
|---|---|---|
| `main` (direct) | Repo, layout, this roadmap | done |
| `docs/decisions` | Records 0001–0004 | done |
| `feat/skeleton` | CMake build, `Core/` library + `optum` CLI, submodules (nlohmann/json, CLI11, Catch2), tests, GitHub Actions CI with sanitizers | 2–3 days |

### Phase 1: Break down (weeks 2–7)

| Branch | Job | Size |
|---|---|---|
| `feat/ir-core` | IR types in C++, JSON Schema, load/save, merge two graphs, `docs/ir.md` | 1 week |
| `perf/ir-json` | Streaming JSON reader/writer (e.g. simdjson or a SAX parser) and lighter node storage; target: the 1M-node graph loads in under 2 s and 1 GB | 3–4 days |
| `feat/fixtures` | 7 sample programs (6 Python, 1 C) with hand-checked expected graphs, conventions in `docs/frontends.md`, and `optum score` (precision/recall per edge kind, hard edges separately) | done; add more as frontends grow |
| `feat/frontend-python` | tree-sitter integration; modules, functions, classes, calls, imports, HTTP (`requests`, `httpx`) and SQL (`sqlite3`-style `execute`) | done: 100% precision / 95% recall on samples, 93.5% recall on the stdlib ([notes](notes/2026-11-18-python-frontend-eval.md)) |
| `feat/export` | DOT, SVG (via Graphviz) and Mermaid; views: `--level module`, `--focus`, `--edges`, `--no-inferred` ([docs/diagrams.md](diagrams.md)) | done |
| `feat/frontend-protocol` | Adapter protocol ([docs/protocol.md](protocol.md)): any program, any language; built-in Python frontend behind the same interface; first adapter: n8n workflows (Python); shared id rules so tools meet on one node | done |
| `feat/frontend-js` | JS/TS via tree-sitter: ES modules and CommonJS, classes, `this`/`super`, TS annotations, `fetch`/`axios`, SQL | done: 100% precision / 97% recall on samples, 79% recall on npm from runtime profiles ([notes](notes/2026-11-18-js-frontend-eval.md)) |
| `feat/trace-verify` | `optum verify` and tracers for Python (`sys.setprofile`) and JS (V8 profiles) in `Core/tracers/`; trace format; misses by reason ([docs/verify.md](verify.md)) | done |
| `feat/viewer` | A local web page for big graphs | moved to the backlog at v0.1: diagrams with `--focus` / `--level` / `--edges` cover it for now |
| `feat/frontend-c` … `feat/bin-rules` | Binaries: 7 stages from the C source frontend and an ELF reader to CGL-style structure memory and verified identification. See [plans/binary.md](plans/binary.md) and [decision 0005](decisions/0005-binaries.md) | 9–13 weeks; stages 1–4 (C source, corpus, ELF reader, lifting) first, ~5 weeks |

*Update 2026-11-30:* the per-language tracers in `Core/tracers/` are retired in waiting. One kernel observer (`Core/observe/`), a made-by layer and thin per-language tools replace them as ground truth: [docs/observer-architecture.md](observer-architecture.md).

**Gate v0.1 (passed 2026-11-18, see [CHANGELOG](CHANGELOG.md)):** run `optum graph` on a real mixed-language repo (Python plus JS, about 10k lines)
and get a navigable graph. Speed check: a 1M-line Python codebase graphed in under a minute on
this machine (32 cores). On the fixtures: call-edge precision ≥ 95% and recall ≥ 90%
against the hand-checked graphs, with the trace check agreeing. Binary stages 1–4 are done (binaries in the graph with their imports and
APIs); stages 5–7 can continue into Phase 2.

### Phase 2: Optimize (weeks 8–12) ✓ done (v0.2)

Start by suggesting; rewrite automatically only once the suggestions are trusted.
The plan, with answer keys for every analysis: [plans/phase2.md](plans/phase2.md). What shipped:
[changelog](CHANGELOG.md).

| Branch | Job | Status |
|---|---|---|
| `feat/diagnose` | `optum diagnose`: the report (Markdown for people, JSON for agents) and its first finding, overlapping glue ([diagnose.md](diagnose.md)) | done (#31) |
| `feat/analysis-unused` | Unused code and code only tests use, with `attrs.local` / `attrs.referenced` from the frontends | done (#36) |
| `feat/analysis-dupes` | Duplicated logic: CGL structure memory on source code (exact, renamed, near copies) | done (#37) |
| `feat/analysis-entities` | The same data in several places (classes, tables, API payloads), matched by identity, never coincidence; regulated forms left apart | done (#38) |
| `feat/rewrite-one` | The first automatic fix: merge exact duplicate Python functions and methods, gated by the project's tests ([fixes.md](fixes.md)) | done (#39, #40) |
| `fix/diagnose-own-code` | Leave vendored, build, example and generated code out of findings (from the stress test) | done (#41) |

**Gate v0.2** (on a real repo, the report finds duplications a person agrees with, and one
automatic rewrite merges with all tests still passing): **met**, see the [real-repos
note](notes/2026-11-19-real-repos.md).
- Duplications: on sympy and sphinx, a random 12 duplicate groups read side by side were all real
  copies (plus 15 of 15 on the standard library). They were checked by Claude: worth a look by a
  person outside the project before calling the report trusted.
- Rewrite: 8 merges applied in copies of real projects with their own tests passing before and
  after: sympy (6 merges, 1,906 tests) and networkx (2 merges, 1,413 tests). The test gate also
  caught a bug of the fix's own (two merges making an import cycle together) and restored every
  file; it's fixed.

Not measured yet: the same-entity finding on real business code (classes, tables and payloads
side by side); that's what Phase 3's test company is for.

### Phase 3: Unify (weeks 13–16, can stretch to 24)

**Requirements carried from Phase 2:**
- **Records match by identity, never by coincidence.** Merging data across tools (the CRM's
  customers and the shop's) links records by a shared id or key (email, external id, a crosswalk
  of each tool's ids), or a temporary id assigned while comparing; two customers with the same name
  or the same order total are not the same customer.
- **Regulated forms are never merged or rewritten:** tax, legal and medical records stay in their
  required form (see the same-entity rules in [diagnose.md](diagnose.md#the-same-data-in-several-places)).

This is the "test company" from section 11 of the concept doc, kept small, and modeled on a real business from the interviews (see [0004](decisions/0004-measuring-graph-accuracy.md)): the same kinds of tools and the same glue, swapped for open-source stand-ins.

| Branch | Job | Size |
|---|---|---|
| `feat/testco` | Docker Compose with open-source stand-ins for the interviewed company's tools (e.g. Odoo for ERP, a help desk, n8n for its glue) and a data generator | 1–2 weeks |
| `feat/frontend-saas` | Adapters reading those tools' APIs, schemas and n8n workflows into IR | 1–2 weeks |
| `feat/unified-model` | Merge the per-tool graphs into one company graph: shared entities, one flow (e.g. order-to-cash) | 1 week |
| `feat/generate-one-flow` | Generate a small owned service that replaces the glue for that one flow | 1–2 weeks |
| `feat/parallel-run` | Run old and new side by side on generated data and reconcile the results record by record | 1 week |

**Progress (2026-11-22):** the detailed plan and its branches are in [plans/phase3.md](plans/phase3.md).
Stage 1 (the automation glue) and stage 2 (the spreadsheet and the forms tool, with their glue) have
run all five steps with a rehearsed fallback ([testco/README.md](../testco/README.md)). Records move by
identity with `optum link` ([link.md](link.md)); before and after numbers come from `optum model
--compare` ([simplicity.md](simplicity.md)); stages 3 to 7 are planned ([plans/stages-3-7.md](plans/stages-3-7.md)).
Next plans: [services for teams](plans/services-for-teams.md) and [the workbench](plans/workbench.md).

**Gate v0.3: met (2026-11-22)**, see the [changelog](CHANGELOG.md#v03-unify-first-stages-2026-11-22).
The gate as set in [plans/phase3.md](plans/phase3.md); the original line, kept for the record: one flow in the test company runs on the generated service, the parallel run
reconciles exactly, and the before/after simplicity numbers from section 3.4 of the concept doc
are reported.

**Alongside Phase 3:** the builder's suite (now Optum Suite) (what a UI builder needs from what Optum learned) and
Optum's console (graphs and monitoring around the architect's questions):
[plans/builders-suite.md](plans/builders-suite.md).

## Later improvements (backlog)

From Phase 2:
- **The fix: copied methods across modules** get a shared base class or mixin, instead of one
  module importing another (sympy's `boson.py` importing `fermion.py` for a constructor).
- **The fix: near copies** (a merged version, not one kept) and other languages.
- **`optum graph` reads binaries twice** (the binary frontend, then the name scan for unused code):
  about +1.6 s on dist-packages.
- **Python frontend memory:** call arguments kept for parameter flows and callbacks (+20% peak on
  dist-packages).
- **Unused code:** functions called by name from C (CPython's core, numpy, pyuno) can't be seen in
  Python source; known false findings.

Picked up when they become the bottleneck, not before. Each is a small branch of its own.

- **Python frontend:** read type hints (`def f(source: Tokenizer)`); track return types of project
  functions (`x = make_client()`); decorator factories and dispatch tables (the "hard" edges);
  calls into third-party SDKs (`stripe.Charge.create()`) as `saas:` edges.
- **JS/TS frontend:** types for destructured parameters (`({gen}: Ctx)`); object-literal methods
  as nodes; `axios.create({ baseURL })` clients; `tsconfig.json` path aliases; a runtime recall
  check for TypeScript.
- **n8n adapter:** JavaScript in Code nodes; raw SQL in `executeQuery`; link `executeWorkflow` to
  the called workflow.
- **Diagrams:** dark mode; draw package containment as nesting; a local web viewer for big graphs.
- **Speed:** `perf/ir-json` (streaming JSON), once graphs get big enough to need it.

## Alongside the code

- **Interviews (concept doc section 11).** First one by mid-December 2026, using the checklist
  in [0004](decisions/0004-measuring-graph-accuracy.md); then one or two a month during Phases 1–2. They cost little, and they tell you whether Phase 3 should
  target the right flow. The concept doc's business case rests on the replaceable share of SaaS
  spend, and only those conversations can measure it.
- **CGL.** Reuse from `~/Projects/AI` deliberately: copy or depend on a specific piece when a
  branch needs it (most likely in `feat/analysis-dupes`), and record what was taken in
  `External_Libraries/README.md`.

## Risks to the plan itself

| Risk | What to do |
|---|---|
| Binary identification swallows months | Stages 1–4 deliver value on their own; the research stage (`exp/bin-skeletons`) is time-boxed ([plan](plans/binary.md)) |
| The IR keeps changing and breaks every frontend | Version it; fixtures with expected graphs catch breakage at once |
| C++ slows early progress |  Keep branches small; lean on tree-sitter and libraries instead of writing parsers |
| "Perfect graph" never feels done | The gate is the precision/recall number, not a feeling |
| The viewer turns into a front-end project | Use an off-the-shelf graph library (Cytoscape.js); no custom rendering |
