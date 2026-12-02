# Checking a graph against what ran

`optum graph` reads code without running it. `optum verify` checks the result against calls
observed while the code actually ran: how many of them the graph has, and why it misses the rest.

Traces come from the kernel observer's calls layer, with no code in the program
([observer-architecture.md](observer-architecture.md)). It needs root, so it runs in the lab VM;
CI's checks read traces it recorded (`observed.trace.json` beside each sample,
`tools/lab/record_verify_traces.sh`).

```sh
# Python (CPython 3.12): every call, counted in the kernel
sudo optum-observe --calls-only -- env PYTHONPERFSUPPORT=1 python3 app/main.py > calls.jsonl
python3 Core/observe/lang/python/py_calls_to_trace.py calls.jsonl --root app/ -o trace.json

# JavaScript (Node, interpreter only): every call, named from V8's code log and the graph
sudo optum-observe --calls-only --comm node --node "$(command -v node)" > calls.jsonl &   # then:
node --jitless --log-code --logfile=logs/v8-%p.log --no-logfile-per-isolate app/index.js   # stop the observer
optum graph app/ -q -o graph.json
python3 Core/observe/lang/js/js_calls_to_trace.py calls.jsonl --logs logs/ --graph graph.json --root app/ -o trace.json

optum graph app/ -q -o graph.json
optum verify graph.json trace.json            # or --json, and --min-recall 0.9
```

The report gives the observed calls, how many are in the graph (`exact` or `inferred` edges), and
lists the missed ones by reason:
- **no edge between the two nodes:** both functions are known, but the graph doesn't connect them
  (typically a call through a callback, a dispatch table or `getattr`);
- **the callee isn't a node,** or **the caller isn't a node:** something the frontend didn't
  recognise as a function.

## The trace format

Any tool can write one, so other languages can be checked too:

```json
{"trace_version": "0.1", "source": "app/", "calls": [{"from": "py:app.main", "to": "py:app.util.load", "count": 3}]}
```

Ids are the graph's node ids. Self-calls are ignored, and repeated pairs count once.

## What a trace records

The observer's calls are converted by each language's adapter, with the rules of the tracers they
replaced (`python_trace.py`, `js_profile_trace.py`, retired in December 2026), so recall figures
before and after compare:

| | Python (`py_calls_to_trace.py`) | JavaScript (`js_calls_to_trace.py`) |
|---|---|---|
| How | every frame evaluation, counted in the kernel | every call into V8's interpreter, counted in the kernel |
| Counted | every call made by a call instruction (read from the same Python's bytecode), direct or indirect (callbacks, dispatch tables, `getattr`) | caller → callee functions of the project, named from V8's code log |
| Left out | class bodies running, operators, property access: not calls in the source; a generator's resumptions (its call is counted when it starts) | V8's own builtins between the two |
| Constructors | `Cls()` → the class actually built (the type of the running `__init__`/`__new__`'s first argument); `super().__init__()` → that `__init__` | a constructor frame → its class, unless the graph has an explicit `super(...)` call |
| Ids | as the Python frontend names them, `@def` included | from the graph, by file and line |

In JavaScript, a class without a constructor runs an implicit one: its frame counts as the class
(`new Sub()`), and the base constructor it calls (an implicit `super(...)`, not in the source) is
left out.

Known limit: in Python, `init = super().__init__; init(...)` is recorded as a call to the class.

## Results so far

| Code | Observed calls | Recall | Notes |
|---|---|---|---|
| Python samples | | 100% | except `dynamic`: 50%, the 5 hard edges by design |
| Python 3.12 standard library (`tests/tools/stdlib_workload.py`) | 533 | **86.9%** | v0.1 was 70.6% (73.4% on today's trace); see the [Python note](notes/2026-11-18-python-frontend-eval.md) |
| npm (11 offline commands) | 105 | 79.0% | most misses: commands loaded by computed name |

npm, since computed requires, return values and callbacks are followed: **98.1%** of 104 observed
calls (the [JS note](notes/2026-11-18-js-frontend-eval.md)).
