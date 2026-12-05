# Optum as a desktop application

Status: phase 1 done (window, launcher, versions and updates); phase 3, the frame, in progress.

## The change

Today, Optum Audit is a program you start (from a terminal on Linux, or by double-clicking on Windows, which still opens a console). It starts a small server on 127.0.0.1 and opens your browser at a page. The goal is an application:
- it has its own window, icon and Start-menu or launcher entry;
- no terminal and no browser tab;
- it can grow to hold the Suite and the Workshop beside the Audit.

## Recommendation: a native window around the same pages, in C++

The Audit's screens are already HTML, CSS and JS (`Core/app/`), embedded in the binary, with the logic in C++ (`Core/src/app.cpp`). A native web view can show those same pages in a real window. Nothing gets rewritten.

| | **webview (C++, MIT)**, recommended | Tauri (Rust) | Electron |
|---|---|---|---|
| Fits the C++ core rule | yes: one C++ program | adds Rust | adds Node |
| Download size | about 2 to 3 MB, as now | about 5 to 10 MB | 100 MB or more |
| Windows | WebView2: built into Windows 11, and on Windows 10 with Edge; no DLL to ship | WebView2 | bundled Chromium |
| Linux | the system's WebKitGTK (on GNOME desktops; one package elsewhere) | WebKitGTK | bundled Chromium |
| Reuses `Core/app/` as is | yes | yes | yes |

The cost on Linux is that WebKitGTK can't be linked statically. The Linux download becomes an AppImage, plus a `.deb`, that depends on `libwebkit2gtk-4.1`. That rules out Ubuntu 20.04, which only has 4.0, but covers everything newer. If WebKitGTK is missing, the app falls back to today's behaviour of opening the browser, and says so.

## Phases, one PR at a time

1. **The Audit in a window.**
   - `optum-audit` opens a window showing today's pages, instead of the browser.
   - The local server and its token stay for now, so the pages need no changes.
   - Windows builds as a GUI program, so no console appears.
   - Linux ships as an AppImage and a `.deb` with a desktop entry and icon.
   - Unsigned, as now. The site and READMEs say "install" instead of "run".
2. **No open port.**
   - The pages talk to the C++ side through the web view's own bridge (`bind`), not HTTP. No other program on the computer can reach the app.
   - Telemetry and "Forget everything" behave as now.
3. **An app frame.**
   - A sidebar: Audit, Suite, Workshop, Settings.
   - Settings holds the telemetry choice, data location and an update check. The update check is a network call, so it's off until the person turns it on.
4. **The Suite in the app.**
   - The Suite pages (`Core/console/suite.html` and the user's frontend plans) open in the frame.
   - They connect to an `optum serve`: on this computer (Linux), or the customer's own server (the customer-hosted default).
   - The sign-in stays as it is in `serve`.
5. **The Workshop in the app.**
   - Guided screens over the engine's commands: model, plan, generate, replay, gate.
   - Each screen shows what the CLI shows, and the audit chain records each step.
   - The engine (`optum_core`) is Linux-only today. Choices for Windows:
     - **(a)** Windows talks to a Workshop on the customer's Linux server;
     - **(b)** port the core: 7 of 54 sources use POSIX headers. The observer stays Linux (eBPF).

The CLI stays: it's what tests, the AI brief and the MCP layer drive.

## Decisions (the user, 2026-12-04)

1. **The window:** webview in C++.
2. **The repo:** this one.
3. **Workshop on Windows:** port the core. The observer stays Linux (eBPF).
4. **The frame:** the application mirrors the Suite web page already built (`Core/console/suite.html`: the isometric Scene and the dev tools). It has two main parts, **Workshop** and **Suite**; Claude designs the rest.
   - **Workshop:** the engine side. Audit (finding the tools, the person's say, the report) is where it starts. Then the model, plan, generate, replay and gate, as guided steps.
   - **Suite:** the Scene, the flows and the dev tools, as in the web page.

The approach: make it exist first, then make it better. Each phase ships the smallest working version.

So phase 3 builds the frame around the Suite page's look, phase 5 includes the Windows port of `optum_core`, and phase 4 runs locally on both platforms once that port is done.

## The layout (approved 2026-12-05)

```
Dashboard            the numbers so far, in one place (the home)
WORKSHOP  Audit      the guided steps: find, decide, price, report
          Findings   what could go and why, with the evidence
          Plans      replacing a tool in stages: plan, build, replay, gate, approvals
          Safety     the audit log, data requests, retention, access
SUITE     Scene      the isometric view of the systems
          Flows      process maps; today's beside the proposed
          Proposal   the suggested frontend and back end, A/B compare
          Develop    editor, live preview against the mock, "open in your IDE"
          Data       every number as a table
Settings             version and updates, usage data, your AI (MCP), your data
```

Order, a PR each:
1. The frame, with the Audit inside it. *(done, 0.3.0)*
2. The Dashboard. *(done: it fits the window. The figures; hours a week on your tools, as a chart; what needs
   attention (cancel before a renewal, paid but barely used, undecided, no prices yet); and each tool's weekly use,
   hours, cost, cost per hour of use and verdict, in a scrolling table. Joined in C++: `dashboard()`, `/api/dashboard`.)*
3. The Assistant page and AI connections: a chat with your own AI limited to Optum's tools, and the three MCP
   servers managed in one place, each switched on separately. Two PRs: the connections panel, then the chat.
   *(The connections: done. The chat: any AI, not one vendor's. A provider-neutral core (`Assistant`, C++) turns
   each provider's output into the same events, and the page draws only those. Providers now: Claude Code (its
   CLI, headless, with no built-in tools and only Optum's MCP server) and any OpenAI-compatible server over
   http:// (Ollama, LM Studio, llama.cpp, vLLM), for which Optum runs the tool loop itself, offering only the
   tools allowed in AI connections and logging each call. Then services over https:// with the person's own key
   (presets: OpenAI, Anthropic, Google Gemini, OpenRouter; any other OpenAI-compatible address): TLS from Mbed TLS,
   certificates checked against the system's; keys kept by service in the data folder (owner-only), never sent
   back to the page, never over plain http:// except to this computer, never echoed in an error. Next: more agent
   CLIs (Codex, Gemini CLI) and conversations kept on disk.
   Any other MCP-capable app links through AI connections.)*
4. Scene, Flows and Data, from the Suite.
5. Proposal and Compare.
6. Develop and the IDE link.
7. The Workshop pages.

Pages that need a company model, and so the Linux-only Workshop, say so until the core is ported.

**Focus (2026-12-05):** a complete **Solo** product first: one person, local only. The team and company product comes after collaborators and investment, so the pages that need it stay "coming" until then.

**Accounts** come later, after SOC 2:
- creating an account does the onboarding;
- logging in on a new device asks "Track this device to this account?";
- Optum's own people are then never scanned as the customer's.

Until then everything stays on the device.
