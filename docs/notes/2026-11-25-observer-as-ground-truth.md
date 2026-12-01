# The kernel observer as the plateau's ground truth

*2026-11-25. Measured in the lab VM (tools/lab/lab.sh, Ubuntu 24.04, kernel 7.0, CPython 3.12.3,
gcc 13.3). Scripts: `tools/lab/plateau_py.sh`, `tools/lab/plateau_c.sh`, `tools/lab/compare_c.py`.*

The plateau loop ([docs/plans/plateau.md](../plans/plateau.md)) scores Optum's static graphs
against ground truth from per-language tools:
- **Python:** a tracer inside the process (`Core/tracers/python_trace.py`).
- **JavaScript:** a profiler.
- **C:** the compiler's static call graph (`gcc -fcallgraph-info`).

This note measures whether the kernel observer can replace them. It watches from outside the process
and has no per-language code beyond a runtime's memory layout.

## Python: the observer against the tracer

The observer: a uprobe on CPython's frame evaluation, run with `PYTHONPERFSUPPORT=1`, which makes
every call pass through it; the counts are aggregated in the kernel (`Core/observe/lang/python/py_calls.bt`).
Both ran the same test suite. Where they disagree, Optum's static graph of the source says which is
right.

| Repo | Tracer's edges seen by the observer | Tracer-only edges that are calls in the source | Observer-only edges that are calls in the source | Observer / tracer time |
|---|---|---|---|---|
| attrs | 237 / 237, counts identical | — | — | 68 s / 411 s |
| marshmallow | 308 / 308 | — | — | 10 s / 53 s |
| pyparsing | 338 / 338 | — | 2 / 2 | 6 s / 20 s |
| boltons | 542 / 544 | 0 / 2 | 15 / 16 | 12 s / 51 s |
| click | 628 / 630 | 0 / 2 | 4 / 4 | 50 s / 259 s |
| more-itertools | 80 / 95 | 0 / 15 | 31 / 31 (6 found by reading the source) | 11 min / 1 h 42 min |

**Every edge the observer misses is a tracer error. Every edge only the observer has is a real
call.** The disagreements come from generators:
- **The observer** counts a generator function's call where it is made (its frame starts, to build
  the generator).
- **The tracer** counts resumptions made at a call instruction (`list(gen)`, `next(g)`). So it misses
  `for x in gen()` entirely, and credits a returned generator to whoever consumes it. The tracer's
  other errors are a finalizer run by garbage collection (`__del__`), counted as a call.

So the tracer's ground truth undercounted Optum's recall on generator-heavy code.

**Gaps in Optum's Python frontend that the observer exposed:**
- calls through a variable holding a function (`algorithm(items)`);
- calls through an alias (`batched = _batched`);
- inherited methods called on a subclass.

## C: the observer against the compiler's call graph

The observer: a uprobe on every function of the binaries the code is built into, counting
(function, return address − 1) in the kernel and naming both ends from the binary's own symbols and
DWARF (`Core/observe/lang/native/native_calls.bt`). Repos are built with `-O0 -fno-inline`, like the
reference, and run with their own tests.

| Repo | Observed edges | In gcc's graph | Through function pointers (gcc can't name the target) | Unexplained | gcc's edges among functions that ran, seen | Optum's graph has |
|---|---|---|---|---|---|---|
| jansson | 504 | 490 | 13 | 1 (a recursive call via a GCC alias) | 99.6% | 98.8% |
| libyaml | 307 | 304 | 3 | 0 | 70.5% | 100% |
| libuv | 1,062 | 1,045 | 17 | 0 | 94.7% | **75.2%** |
| lua | 3,231 | 3,040 | 191 | 0 | 96.1% | 93.7% |
| zstd | 1,606 (+596 in the CLI, which gcc's graph didn't compile) | 1,567 | 38 | 1 (a multithreaded-build function) | 88.6% | 77.0% |
| mbedtls 3.6.2 | 5,006 | 4,841 | 165 | 0 | 88.3% | 93.9% |

**Every observed edge is a real call:** it is in the compiler's graph, or it is a call through a
function pointer whose target the compiler can't know. The observer adds those **427 indirect
targets**, which no static reference has. The coverage column is the share of the compiler's edges
the test suites exercised. It is a property of the tests, not the observer.

**The C frontend gaps this shows:**
- libuv at 75% and zstd at 77%: calls Optum's static C graph doesn't have, now listed exactly
  (`compare_c.py --json`, `optum_missed`).

## Other compiled languages

The same native probe and converter, unchanged, on one program written in C++, Go and Rust (a loop,
dynamic dispatch through a virtual method, interface and trait object, recursion): every edge and
count is right in all three (`tools/lab/check_observe_langs.sh`). Names are demangled; Go's
compiler-made interface wrappers are passed through.

## Ruby and Java: the runtimes' own probes (2026-11-28)

Ruby 3.2 and OpenJDK 21 announce every method's entry and return through built-in probe points
(USDT): `ruby:method__entry` and `hotspot:method__entry`. `Core/observe/lang/usdt/usdt_calls.bt` keeps a
stack per thread in the kernel, so each entry's caller is the frame below. Calls made in blocks and
lambdas count as their enclosing method's, as in the source. On the five-language fixture, every edge
and count is right in Ruby and Java, as in C++, Go and Rust (`tools/lab/check_observe_langs.sh`).

What each runtime needs:
- **Java 21:** start the JVM with `-XX:+DTraceMethodProbes` (the older `-XX:+ExtendedDTraceProbes` is
  gone).
- **Ruby 3.2:** probes for Ruby methods fire only while a call hook is on, so load
  `RUBYOPT=-r Core/observe/lang/usdt/ruby_probes_on.rb` (an empty TracePoint). Its cost is that of an
  empty hook per call, not yet measured on a real suite.
- **Both:** the observer attaches to the running process (`-p`), because the probes are guarded by
  flags in the process's memory. Ruby copies a class's name for every call, so classes are keyed by
  their text.

Not yet measured: a real Ruby or Java project's test suite. Optum has no Ruby or Java frontend to score
against, so the reference would be a TracePoint (Ruby) or JFR (Java) recording of the same run.

## JavaScript (Node): the observer against the profiler tracer (2026-11-28)

**How it works** (`Core/observe/lang/js/js_calls.bt`):
- With `node --jitless` (a runtime flag), every JavaScript call goes through
  `Builtins_InterpreterEntryTrampoline`, which is file-backed in the official node binary. A uprobe
  there sees all of them.
- The callee is the JSFunction in `rdi`. The caller is the nearest frame below whose function has
  bytecode: frames of V8's own functions (`Array.prototype.sort` calling a comparator) and of stubs
  (`new`) are walked past, as the Python observer walks past C.
- The offsets come from the binary's own V8 metadata (`v8dbg_*`, `Core/observe/lang/js/v8_offsets.py`).
- Functions are named from V8's code log (`--log-code`, one log per process), which gives each
  function's name, `file:line:col`, and the address it is counted by.
- `js_calls_to_trace.py` maps the functions to Optum's graph by the profiler tracer's own rules.

The profiler tracer ran on the plateau's recorded CPU profiles. Both were mapped to the same graph;
the source graph judges where they disagree.

| Repo | Profiler's edges seen by the observer | Profiler-only edges that are calls in the source | Observer-only edges in the source graph | Observer |
|---|---|---|---|---|
| commander | 209 / 213 | 0 / 4 | 86 / 98 | 307 edges, 110 processes |
| chalk | 16 / 16 | — | 10 / 12 | 28 |
| marked | 131 / 138 | 0 / 7 | 42 / 57 | 188, 294 M calls |
| semver | 242 / 258 | 0 / 16 | 42 / 56 | 298, 54 test processes |
| yargs | 236 / 242 | 0 / 6 | 115 / 132 | 368 |

**None of the 33 profiler-only edges is a call in the source.** They are sampling artifacts: an
inlined function's callee credited to the function above it (`compare → SemVer.compareMain`, where
`SemVer.compare` makes that call).

**The observer adds 355 edges the profiler's sampling missed.**
- **295 are in the source graph.**
- **The other 60 are real calls that Optum's static JS frontend doesn't resolve.** They match the
  round 1 report's hand-found gaps, now listed exactly: methods with symbol keys (`[kFreeze]()`,
  yargs), calls on array elements (`set[i].test()`, semver), functions held in a variable or chosen
  by a conditional (`ltefn = lte`, `blockType ? _Lexer.lex : _Lexer.lexInline`), and hooks
  registered at run time (marked).

**Limits:**
- **Child processes started without the flags.** A test that spawns `node` itself doesn't pass on
  `--log-code`, which Node won't take from `NODE_OPTIONS`, so its calls can't be named (commander's
  executable-subcommand tests: 67 processes).
- **Test runners that restart themselves.** mocha's `bin/mocha.js` restarts itself for node
  options; its `lib/cli/cli.js` runs in place.
- **Ubuntu's Node** lacks the trampoline's symbol.
- **Speed:** `--jitless` makes runs slower (marked's suite took 19 minutes).

## What this means for the plateau loop

- **Replace the per-language tracers with the observer as ground truth.** It is source-accurate where
  the tracer isn't, and 2–9× faster. For C it is run-time truth, including indirect calls, where the
  loop had only static truth.
- **The static frontends stay for now.** The observer only sees code that runs: the coverage column
  shows how much of each repo's code the tests reach. Retiring a frontend needs that share measured
  on real use, not tests.
- **Still per runtime:** CPython's layout (3.12 measured; 3.13+ publishes its own), and V8's (read from
  each Node binary's own metadata). Ruby and Java use their built-in probes. Not yet done: PHP (also
  has built-in probes).
- **Prototype tooling:** bpftrace scripts plus Python converters. Moving them into `optum-observe` is
  the step after.
