# Optum

Optum breaks software down into one graph of what it does, simplifies it, and rebuilds a company's
tool sprawl as one system the company owns. See [Optum-concept.md](Optum-concept.md) for the full
concept and [docs/ROADMAP.md](docs/ROADMAP.md) for the build plan.

**The names.** Optum is the whole, in two parts:
- **Optum Workshop:** the back end: learning a company's systems, finding the waste, and generating,
  checking and polishing the replacement.
- **Optum Suite:** the frontend workbench, where developers build on what the Workshop hands off.

It's offered as **Optum Solo** (one person or a small business), **Optum Teams** (one team or
branch), **Optum Overhaul** (the whole company, team by team) and **Optum Audit** (consulting only:
findings and a proposal, nothing built). See [docs/plans/engagement.md](docs/plans/engagement.md).

Status: **v0.3 (Phases 1 to 3's gate met, [changelog](docs/CHANGELOG.md)): a test company's tools
learned from outside and replaced in stages.** `optum diagnose <dir>` reports waste (tools doing the same job, unused
code, duplicated logic, the same data in several places), and a first automatic fix merges
duplicated Python code when it's safe and the tests agree. Built-in frontends for **Python**, **JavaScript/TypeScript**, **C** and **x86-64 ELF binaries**:
`optum graph <dir>` breaks a codebase down into one graph (the Python 3.12 standard library,
285k lines, takes about 0.15 s).
Other languages and tools plug in as adapters in any language ([docs/protocol.md](docs/protocol.md));
the first one reads n8n workflows:

```sh
./build/debug/Core/optum graph tests/fixtures/programs/mixed/crm_glue \
    --adapter "python3 Core/adapters/n8n/optum_n8n.py" --level module -f svg -o overlap.svg
```

## Optum Suite, quickly

```sh
git clone https://github.com/Scramblehub/Optum.git && cd Optum
./suite --open
```

The first run fetches the libraries and builds the suite, which takes about a minute. Later runs only rebuild what changed. On the first run it also asks you to choose an admin name and password. Then it serves the demo company at http://127.0.0.1:8400/, and you sign in with that name and password.

| Option | What it does |
| --- | --- |
| `--model M --recordings R` | Serves your own company instead of the demo |
| `--port N` | Uses another port |
| `--static` | Opens the demo's page as a file: no build, no server, no sign-in. The mock preview and the terminal need the server; the rest of the page works without it. |

It needs `build-essential cmake git libssl-dev`. The script says what is missing, if anything. To add another person: `build/release/Core/optum users add NAME` (they're a viewer by default; add `--role admin` for an admin). The users live in `~/.config/optum/users.json`. Exposing the suite through a tunnel is covered in [docs/serve.md](docs/serve.md).

## Build

Needs GCC 13+ (C++20) and CMake 3.25+.

```sh
git clone https://github.com/Scramblehub/Optum.git && cd Optum
git submodule update --init --depth 1
cmake --preset debug && cmake --build --preset debug -j
ctest --preset debug
./build/debug/Core/optum graph .
```

Commands:

| Command | Does |
|---|---|
| `optum graph <path> [-o out] [-f json\|dot\|svg\|mermaid]` | Break code down into a graph: Python, JS/TS, C, ELF binaries, plus any adapters |
| `optum diagnose <path> [-f markdown\|json] [-o out]` | Report waste: tools doing the same job, unused code, duplicated logic, the same data in several places; with evidence and confidence ([docs/diagnose.md](docs/diagnose.md)) |
| `python3 Core/fixers/merge_duplicates.py <dir> --optum <optum> [--test cmd] [--apply]` | Merge exact duplicate Python functions and methods, only when safe and the tests agree ([docs/fixes.md](docs/fixes.md)) |
| `optum export <graph.json> [-o out.svg]` | Draw a saved graph, or cut a smaller one from it |
| `optum frontends [path] [--adapter cmd]` | List frontends and which files each would read |
| `optum syntax-tree <file>` | Developer aid: the tree-sitter syntax tree of a `.py`/`.js`/`.ts`/`.c` file |
| `optum disasm <binary>` | Research aid: an ELF binary's functions and instructions, as JSON |
| `optum check <files...>` | Validate graph files; errors name the exact field |
| `optum merge <files...> [-o out.json]` | Merge graphs by node id |
| `optum score <expected> <produced>` | Precision and recall of a produced graph against a hand-checked one |
| `optum verify <graph.json> <trace.json>` | How many calls observed at runtime the graph has ([docs/verify.md](docs/verify.md)); traces now come from the kernel observer (`Core/observe/`, [docs/observer-architecture.md](docs/observer-architecture.md)), the per-language tracers being retired in waiting |
| `optum infer <recordings> [--n8n flows] -o out/` | Each tool's behaviour learned from recorded traffic: operations, callers, fields, status changes; automation flows that never ran ([testco/README.md](testco/README.md)) |
| `optum model <dir> --deployment d.json [--recordings r/] [--n8n flows/]` | What each component does to which data, and whether it could go: a class (removable, essential, unknown...) with its reasons, evidence and confidence; `--check model.json` lists conclusions whose inputs changed ([docs/plans/capabilities.md](docs/plans/capabilities.md)); with the simplicity figures (services paid for, places a customer is kept, lines of glue, integrations), and `--compare before.json after.json` sets two models' figures side by side, refusing when they can't be compared ([docs/simplicity.md](docs/simplicity.md)) |
| `optum recordings expire DIR --keep-days N --audit LOG` / `delete DIR --audit LOG (--tool T \| --before TIME \| --client C \| --all)` / `verify-deleted DIR --audit LOG` | Retention and deletion on request, with proof: removed records' line hashes and the files' hashes before and after go into the hash-chained audit log in one entry; refuses on a broken log; `--dry-run` shows what would go ([testco/README.md](testco/README.md)) |
| `optum console model.json [--stage state.json] [--audit log.jsonl] [--cost c.json] [--replay r.json]... [--generated DIR]... -o console.html` | One self-contained HTML page over a saved model: what could go and why, capabilities, the workflow as a process map, the stage and its audit log, the business case, the replay proof and the generated replacements with their approvals; no server, nothing sent anywhere ([docs/plans/builders-suite.md](docs/plans/builders-suite.md)) |
| `optum serve --model m.json --recordings r/ --users u.json` / `optum users add NAME --role admin` | Optum Suite as a web app on 127.0.0.1: Optum's own sign-in (admin, viewer), the suite and its files, the mock back end in memory, hot reload when the recordings, the model or a `--dev-template` change ([docs/serve.md](docs/serve.md)) |
| `optum plan-service --model m.json --recordings r/ --deployment d.json --target ID` | What a replacement for one component must do, before any code: its trigger, its steps, where every value comes from (with how many cases support it), and the questions a person must answer ([docs/plans/generator.md](docs/plans/generator.md)) |
| `optum store harvest <code> --store DIR [--recordings r/]` / `list` / `verify` | The store of proven functions the generator copies from: duplicated pure helpers harvested with their sources, cases every copy agrees on, and their origin (in-house first); `verify` re-runs the cases and flags a source that changed ([docs/plans/generator.md](docs/plans/generator.md)) |
| `optum generate --plan p.json --answers a.json --audit LOG --store Core/store -o out/` | A service from an approved plan: refuses without two people's approval of that exact plan (by hash) or with an unanswered question; every line traced to the plan, an answer, the platform or a store entry; deterministic; `MODE=shadow` writes drafts instead of calling ([docs/plans/generator.md](docs/plans/generator.md)) |
| `optum replay prepare --model m.json --recordings r/ --deployment d.json --target ID -o mirror.json` / `run --service DIR --mirror mirror.json` | Recorded days through a candidate service against a mirror built from the recordings (nothing sent anywhere), compared case by case with what the old component wrote: equivalent, differs (with the first difference), or not covered, with the coverage ([docs/plans/phase3.md](docs/plans/phase3.md), the what-if layer) |
| `optum suite --model m.json --recordings r/ -o suite/` | Optum Suite, for the person building the screens: a page of what's used today (each operation, how often, by whom), the entities, each lifecycle with the actions possible per state, and what never ran; `openapi.json` and `types.ts` for the operations in use; a local mock back end over pseudonymised records only that refuses a status change never seen; `suite.json`, the page's data on its own. A saved demo over a made-up company is in [demo/](demo/) ([docs/plans/builders-suite.md](docs/plans/builders-suite.md)) |
| `optum link SOURCE... [--key TOOL.FIELD=NAMESPACE] [--redact] [-f json\|md] [-o out]` | Records about the same person across tools' exports, linked by identity only (an email, a phone with its country code, a declared id; never a name), with the evidence for every link; two records of one tool are never merged, only reported; `--truth` scores it (tests only) ([docs/link.md](docs/link.md)) |
| `optum proposal --stage S --before m.json [--after m.json] [--plan p.json...] [--replay r.json...] [--cost c.json] [--link-before l.json --link-after l.json] [--retire SYSTEM...] [--hand-built NAME=COMPONENTS...] [--deployment d.json]` | A stage's proposed layout of systems, flows and back end against today's, for the suite to draw: plan steps on a retired system moved into the new service, glue left on a retired system flagged, records that are pure copies proposed as references (regulated ones never), optimizations beyond like-for-like listed apart with their evidence (poll to event, search-then-create, unused reads, the same work done twice), each unrehearsed until replayed, every number with its basis (measured with an after model, projected without one, replayed, the cost case's own); Optum proposes no frontend ([docs/plans/workbench.md](docs/plans/workbench.md)) |
| `optum model ... --contracts DIR` | Adds how much of each service is used: kinds of record, operations and fields the company touches against what the service publishes it offers, least used first, with its declared price ([docs/simplicity.md](docs/simplicity.md#how-much-of-each-service-is-used)) |
| `optum scorecard [--model m.json] [--link l.json] [--cost c.json] [--replay r.json...] [--proposal p.json] [--score NAME=FILE...] [--history FILE]` | Every number Optum produces in one place, each with its basis, source and which way is better; with a history file, the change since the last run ([docs/scorecard.md](docs/scorecard.md)) |
| `optum next --model now.json [--previous last.json] [--plan p.json...]` | The loop back: after a stage, the next round of waste, in the services the stage built and in what's left; each finding new, still there or gone since the last round ([docs/loop-back.md](docs/loop-back.md)) |
| `optum answers FILE` / `optum bridges --recordings r/ [--answers FILE]` | The company answers file (interviews, facts, offline steps) as declared evidence; and where a process leaves the software: workflows in two systems joined by a key with a gap of hours or days (CAD to fabrication to QC), proposed for a person to confirm ([docs/answers.md](docs/answers.md)) |
| `optum person --email E --source S.json... --rules R.json [--export X.json] [--verify plan.json]` | A personal data request: one person's records across every tool (duplicates included; shared phones asked, never guessed), the export, and an erasure plan by the customer's rules for two people to approve; `--verify` checks the systems afterwards ([docs/person-requests.md](docs/person-requests.md)) |
| `optum cost --measurements m.json --inputs i.json` | A stage's business case: owning against the SaaS, yearly, line by line, each with its basis (measured, estimate, illustrative, assumption); one-time cost and break-even; the decision against a margin and what would flip it ([docs/plans/phase3.md](docs/plans/phase3.md), What it costs) |

Both `graph` and `export` take view options (`--level module`, `--focus <node>`, `--edges calls,reads`,
`--no-inferred`); see [docs/diagrams.md](docs/diagrams.md).

![A small graph: functions reading from a shop API and sending to a CRM](docs/images/http_glue.svg)

The graph format is documented in [docs/ir.md](docs/ir.md). Schema tests need `pip install jsonschema`.

Presets: `debug`, `release`, and `asan` (AddressSanitizer + UBSan; CI runs all three).

## Layout

| Folder | Holds |
|---|---|
| `Core/` | Optum's own source: the graph model (IR), frontends, analyses, viewer |
| `External_Libraries/` | Pinned third-party submodules; see its [README](External_Libraries/README.md) |
| `tests/` | Tests plus `tests/fixtures/`: small sample programs with known, hand-checked graphs |
| `docs/` | Roadmap, design notes, decision records |

## Working on it

See [docs/CONTRIBUTING.md](docs/CONTRIBUTING.md) for the branch and commit rules.
