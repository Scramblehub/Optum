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
every call pass through it; the counts are aggregated in the kernel (`testco/observe/ebpf/py_calls.bt`).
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
DWARF (`testco/observe/ebpf/native_calls.bt`). Repos are built with `-O0 -fno-inline`, like the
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

## What this means for the plateau loop

- **Replace the per-language tracers with the observer as ground truth.** It is source-accurate where
  the tracer isn't, and 2–9× faster. For C it is run-time truth, including indirect calls, where the
  loop had only static truth.
- **The static frontends stay for now.** The observer only sees code that runs: the coverage column
  shows how much of each repo's code the tests reach. Retiring a frontend needs that share measured
  on real use, not tests.
- **Still per runtime:** CPython's layout (3.12 measured; 3.13+ publishes its own). Not yet done:
  JavaScript (no single entry point, and run-time compiled code), Ruby, PHP and Java (their
  built-in probe points).
- **Prototype tooling:** bpftrace scripts plus Python converters. Moving them into `optum-observe` is
  the step after.
