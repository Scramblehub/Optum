# Optum

**Pay for what you need. Build the rest.**

Optum finds the software a company pays for, measures how much of each tool is really used, and helps replace the rest with software the company owns. It works on the company's own computers, from what it can see: browser history, installed apps, invoices, recorded traffic and the company's own code.

- **Optum Audit:** the app people download from [optumssc.com](https://optumssc.com). It finds your business tools, lets you decide which ones count, prices them from a statement, and writes two things:
  - your report: what to cancel, keep, merge or build;
  - a brief your own AI can build the replacements from.
- **Optum Workshop:** the engine. It learns a company's systems from outside, finds the waste, and generates, checks and replays the replacement before anything is switched.
- **Optum Suite:** the workbench, where people build on what the Workshop hands over. It shows the systems as an isometric scene, alongside the flows, a mock back end and dev tools.

Optum is offered as Solo (one person or a small business), Teams, Overhaul (the whole company) and Audit (findings only, nothing built). See [docs/plans/engagement.md](docs/plans/engagement.md).

## Where it stands (December 2026)

- **Optum Audit 0.3.2 is in beta** for Windows and Linux; macOS comes next. It opens as one app with a sidebar: a Dashboard, the Workshop (the Audit) and the Suite.
  - Downloads are on [optumssc.com](https://optumssc.com#download). They're unsigned for now, and each README says how to open them.
  - Usage data is opt-in, and anonymous. See [telemetry/README.md](telemetry/README.md) for exactly what's sent.
- **Optum is becoming a desktop application,** in two parts: Workshop and Suite. The Audit already opens in its own window instead of a browser tab. The plan, phase by phase, is in [docs/plans/desktop-app.md](docs/plans/desktop-app.md).
- **The Workshop works end to end from the command line** on Linux. On a test company of open-source stand-ins ([testco/](testco/README.md)), it has replaced tools in stages, each step reversible and approved by two people. It doesn't run on Windows yet; porting it is part of the desktop-app plan.

Full history: [docs/CHANGELOG.md](docs/CHANGELOG.md). The original concept: [Optum-concept.md](Optum-concept.md).

## Build

You need Linux, GCC 13+ (C++20), CMake 3.25+ and `libssl-dev`.

```sh
git clone https://github.com/Scramblehub/Optum.git && cd Optum
git submodule update --init --depth 1
cmake --preset debug && cmake --build --preset debug -j
ctest --preset debug
```

There are three presets: `debug`, `release`, and `asan` (AddressSanitizer + UBSan). Run `tools/test_local.sh` before pushing. It runs `asan` and `release`: `asan` is the debug build with sanitizers and runs the same tests, so a separate `debug` run adds nothing. Name presets to run others (`tools/test_local.sh debug`).

Build outputs:

- `build/debug/Core/optum`: the Workshop's command line.
- `build/debug/Core/optum-audit`: Optum Audit on its own, the program people download.

## Optum Audit from source

```sh
./build/debug/Core/optum-audit             # its own window (or your browser, without WebKitGTK)
./build/debug/Core/optum-audit --browser   # always the browser
./build/debug/Core/optum-audit --no-open   # neither: prints the address
```

`optum-audit mcp` lets the person's own AI (Claude Code, Claude Desktop or any MCP client) help with the intake. It sees the tools found as counts, never the history, and suggests include, skip or personal with a reason. The person accepts each suggestion in the app. Its calls are logged in the data folder.

```sh
claude mcp add optum-audit -- ~/.local/bin/optum-audit mcp
```

Its data lives in `~/.local/share/optum-audit` (or `%APPDATA%\Optum Audit` on Windows). Nothing leaves the computer unless the person agrees to send anonymous usage data.

**Release builds** come from `tools/release/build.sh all`, run in the lab VM ([tools/lab/lab.sh](tools/lab/lab.sh)):

- Linux is built on manylinux_2_28;
- Windows is cross-built with MinGW-w64 and smoke-tested under Wine.

The site (`site/`) is deployed with `tools/release/deploy_site.sh`, which also publishes `dist/`'s downloads.

## Optum Suite, quickly

```sh
./suite --open
```

The first run builds what it needs (about a minute) and asks you to choose an admin name and password. Then it serves the demo company at <http://127.0.0.1:8400/>.

| Option | What it does |
| --- | --- |
| `--model M --recordings R` | Serves your own company instead of the demo |
| `--port N` | Uses another port |
| `--static` | Opens the demo's page as a file: no build, no server, no sign-in |

To add a person: `build/release/Core/optum users add NAME [--role admin]`. To expose the Suite through a tunnel, see [docs/serve.md](docs/serve.md).

## The Workshop's commands

`optum <command> --help` gives each command's options. Grouped by what they're for:

| For | Commands |
| --- | --- |
| **Finding the software** | `detect` (this computer's tools), `discover` (what a company pays for and uses), `ledger` (savings from real invoices), `audit-report`, `app` |
| **Reading code** | `graph`, `export`, `frontends`, `check`, `merge`, `score`, `verify`, `made-by`, `disasm`, `syntax-tree`; see [docs/ir.md](docs/ir.md), [docs/diagrams.md](docs/diagrams.md) |
| **Finding the waste** | `diagnose` ([docs/diagnose.md](docs/diagnose.md)), `infer` (behaviour from recorded traffic), `model` (what each component does, and whether it could go), `bridges`, `answers`, `next` |
| **Building the replacement** | `plan-service`, `store`, `generate`, `feature-service`, `class-request`, `provenance`; see [docs/plans/generator.md](docs/plans/generator.md) |
| **Proving it before switching** | `replay`, `gate`, `structure`, `check-service`, `check-requests`, `monitors` |
| **The business case** | `cost`, `scorecard` ([docs/scorecard.md](docs/scorecard.md)), `proposal` |
| **Safety and people's data** | `audit` (a hash-chained log), `recordings` (retention and deletion, with proof), `person` (data requests, [docs/person-requests.md](docs/person-requests.md)), `link` ([docs/link.md](docs/link.md)), `terms`, `access-plan` |
| **The Suite and AI** | `suite`, `serve`, `users`, `console`, `mcp` |

Other languages and tools plug in as adapters, written in any language ([docs/protocol.md](docs/protocol.md)). Adapters for n8n, Make and Zapier are in `Core/adapters/`.

## Layout

| Folder | Holds |
| --- | --- |
| `Core/` | Optum's own source: the engine, the Audit app (`Core/app/`), the Suite page (`Core/console/`), the vendor catalog, adapters |
| `External_Libraries/` | Pinned third-party submodules ([README](External_Libraries/README.md)) |
| `tests/` | Unit tests, end-to-end checks (`tests/tools/`) and hand-checked fixtures |
| `testco/` | The test company: open-source stand-ins, a recording proxy, generated data with a ground truth |
| `site/` | optumssc.com |
| `telemetry/` | The opt-in beta telemetry endpoint (a Cloudflare Worker and D1) |
| `tools/` | The local CI run, the lab VM, release builds and deploys |
| `demo/`, `suite` | A saved Suite over a made-up company, and the one-command launcher |
| `docs/` | Plans, design notes, decision records, the changelog |

## Working on it

Branch and commit rules are in [docs/CONTRIBUTING.md](docs/CONTRIBUTING.md).
