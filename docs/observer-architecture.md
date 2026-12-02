# Observer architecture: one kernel observer, one made-by layer, thin language layers

*2026-11-30. Replaces the per-language tracers as Workshop's ground truth. Evidence:
[the observer as ground truth](notes/2026-11-25-observer-as-ground-truth.md) (Python, C, JavaScript
plateau repos), [multi-language-observer](plans/multi-language-observer.md) (calls across languages),
[made-by: TLS, keep-alive, asyncio](notes/2026-11-28-made-by-tls-keepalive-asyncio.md). Plans:
[kernel-observer](plans/kernel-observer.md).*

## Why the change

Workshop used to need a tracer inside each program, one per language (`Core/tracers/python_trace.py`,
`Core/tracers/js_profile_trace.py`, plus a compiler call graph for C) and a plateau loop per language.
Each tracer changes how the program runs, exists for one language only, and misses what it cannot be
loaded into (child processes, extensions, other languages). The observer sits below the program. It
needs no change to it, sees every language the same way, and joins what one process does to what
another does.

## The layers

```
 Layer 1  low-level kernel observer        Core/observe/  (observe.cpp, bpf/observe.bpf.c,
          syscalls, sockets, files,                        identity.hpp, tls_hello.hpp)
          TLS, process identity
              |
 Layer 2  high-level observer, "made-by"   Core/observe/ (bpf/made_by.bpf.c, made_by.cpp:
          HTTP / SQL / file exchanges and                  optum-observe --made-by) and the core's
          the function that made each one;                 converter (Core/src/made_by.cpp: optum made-by);
                                                           the bpftrace prototype in Core/observe/made_by/
          joined across processes into
          Optum's graph (sends_to, triggers,
          reads, writes)
              |
 Layer 3  thin per-language tools          Core/observe/lang/<language>/
          only to NAME frames, where the
          language needs help
```

### Layer 1: the kernel observer (`optum-observe`, C++ and eBPF)

What it sees from outside the process, with zero code changes in the program: syscalls, sockets
(plain HTTP and Postgres through the write and read paths), file events (paths only), TLS plaintext
at `SSL_write`/`SSL_read` inside the process (before encryption, so no proxy or certificate), TLS
destinations from the hello's server name, and process identity (executable hash, build-id, script
hash, package, unit or container, parent chain; never arguments). Scoped by process name or cgroup,
default-deny. Output is JSON lines on stdout for the converter (`testco/observe/ebpf/to_recordings.py`),
which redacts and pseudonymises before anything is written.

Status: built and verified (2026-11-23 to 25). TLS 36 of 36 calls and statuses against the proxy's
recording; plain sockets 23 of 23; Postgres whole transactions; selftest passes as root in the lab VM.
Connections already open when it starts (a pool's, a keep-alive client's, a server's accepted ones)
are adopted at their first write or read: a descriptor not seen connected is checked against the
kernel's socket, and a connected TCP socket is taken on with its peer; an adopted Postgres
connection is read from its typed messages (no startup message to see), an adopted HTTP stream from
its next request. Checked: `--selftest` (a connection opened before the probes load) and a
psycopg2 connection opened before the observer, its queries read. Go's TLS is read by the made-by
layer (below). Pending: smaller ring-buffer events, whole-body scoring
([game plan](plans/game-plan-2026-11-24.md)).

### Layer 2: made-by (high-level observer)

Layer 1 says a process wrote a request. Made-by says **which function** made it, and joins the two
ends of each connection. At a socket write carrying an HTTP request or SQL statement it reads the
thread's current stack (per language, layer 3), and at the read on the server side it reads the
handler's. The address pair joins them. Output is edges `py:push_order -> http:POST /api/invoices ->
js:routes/invoices.js#create`, written as an Optum graph (`optum made-by --ir`) that
`optum merge` joins with the static graph. Edge kinds: `sends_to`, `triggers`, `reads`, `writes`.

Status: done for Python, Node, PHP and Go, in the C++ observer and core. `check_made_by.sh` 5 of 5 edges across processes and languages;
`check_made_by_more.sh` covers TLS (OpenSSL: Python, libpq, Node's own), Node keep-alive and Python
asyncio, each on a fixture. On the test company, every request of its scripts credited, matching the
static graph (commits 21ab555, 08b187a).
In the C++ observer (`optum-observe --made-by`, `Core/observe/bpf/made_by.bpf.c` and
`made_by.cpp`), moved one language at a time from a bpftrace prototype and checked with the same
fixtures at each step (`tools/lab/check_made_by*.sh`): the write records (HTTP requests and
responses, Postgres, MySQL, the Node preload's marker), each connection's two ends, the stack at
connect, and Python's stack with its names; Node's stack (the frame-pointer walk from the innermost
live JavaScript-to-C++ entry; V8's offsets read from the binary's own ELF symbols, one build per
uprobe cookie, so different Node builds can run side by side), with the stacks at socket-handle
creation, URL parse (fetch) and keep-alive reuse (uv_ref); PHP's executor frames (`--php FILE`,
each build's offsets from `php_offsets.py`, its request-startup probe carrying the build as cookie),
with class, function and file names and each write's request number; TLS (`SSL_write` and
`SSL_write_ex` in each `--libssl` and each Node binary, the ciphertext's write naming the
descriptor; a write that failed before the handshake reported as such); Python asyncio (the stack
at each `call_soon` made by `create_task`, keyed by the task's context). Every bpftrace part is now
in the C++ observer. Fixtures with it: `check_made_by.sh` 5 of 5; `check_made_by_more.sh` keepalive
3 of 3, tls 5 of 5, asyncio 6 of 6, fetch 3 of 3, preload 3 of 3; `check_made_by_php.sh` 6 of 6.
Stack walks run as `bpf_loop` callbacks into a per-CPU scratch space (verified once, whatever their
length), with each runtime's offsets passed in by the loader, never compiled in.

The converter is in the C++ core too: `optum made-by EVENTS --root DIR [--graph] [--v8-logs]
[--n8n PID=LOG --clock S] [--php-build N] [--php-dispatcher Class::method] -o edges.json --ir
observed.json` (`Core/src/made_by.cpp`, with the n8n and PHP layers), reading the observer's events
directly. Every rule of the Python prototype (`made_by_to_trace.py`, retired) carried over, in the same order of maker sources;
one fix: a Postgres Parse message's query is its second field (the prototype took the last but
one, which a parameter list or a cut capture moves). `tests/tools/check_made_by.py` covers each
rule without root (CI); the lab fixtures above convert with it.

Native programs (Go, C, C++, Rust: `--native PATH`): any process that isn't Python, Node or PHP gets
the frame-pointer walk's return addresses; for a `--native` program the observer names each with
the function holding it and the file its debug information declares (the core's ELF and DWARF
readers, compressed sections included), and the converter writes `c:<file>#<symbol>`, as the binary
frontend names it, so the edges join the static graph. Go's TLS is read at
`crypto/tls.(*Conn).Write` (its register ABI; no return probe: Go moves goroutine stacks). Go's
`net/http` client writes each request from its connection's goroutine, with none of the caller's
frames, so a thin Go layer joins them: the stack at `(*persistConn).roundTrip` (on the caller's
goroutine), keyed by the `*Request`, and the next write after `(*Request).write` on that thread.
Fixture `observe-made-by-go` (`tools/lab/check_made_by_go.sh`): 4 of 4, plain HTTP and HTTPS. Not
covered: functions the compiler inlined (no frame of their own at run time; DWARF's inlined
subroutines could name them), Go servers' handlers (net/http writes the response after the handler
returns), Go before 1.17 (stack-based calling convention).

What leaves the observer of each write is only what made-by needs: an HTTP request's method and
path (no query string) and its Host header, a response's status line, SQL with each string literal
blanked at the same length, the preload marker's caller. Authorization headers, cookies and query
values are dropped before anything is written.
Not covered: TLS libraries other than OpenSSL, statically linked or bundled OpenSSL, HTTP/2 inside TLS,
Node requests queued behind `maxSockets`.

### Layer 3: per-language tools, only where a language needs help

A language needs one only when "the function running now" is not visible from the instruction
pointer, because the runtime keeps frames in its own memory or generates code at run time.

| Language | Needs a tool? | Why | Where | Status |
|---|---|---|---|---|
| C, C++, Go, Rust (with symbols) | **No** language tool; one generic probe | functions are in the binary's own symbols and DWARF; return address names the caller | `lang/native/` (`native_calls.bt`) | C: 6 repos, every observed edge real (jansson, libyaml, libuv, lua, zstd, mbedtls); C++, Go, Rust: every edge and count right on the fixture |
| Python | Yes | frames live in CPython's heap; offsets of the thread state and frame are version specific | `optum-observe --calls` (`bpf/calls.bpf.c`, run with `PYTHONPERFSUPPORT=1`), `lang/python/py_calls_to_trace.py` | CPython 3.12 measured; 3.13+ untested; 5 plateau repos match or beat the tracer |
| JavaScript (V8) | Yes | JIT code has no stable addresses; offsets are read from each Node binary's `v8dbg` metadata, functions named from V8's code log | `optum-observe --calls` (V8's offsets read from the binary), `lang/js/js_calls_to_trace.py`, `node --jitless --log-code`; `optum_node_preload.js`, optional and applied by the customer, makes `fetch` credit exact (below) | 5 repos; none of the profiler's 33 extra edges is a call in the source; official Node only (Ubuntu's lacks a symbol) |
| Ruby, Java | Yes, but only to switch on the runtime's own probes | both publish method entry and return as USDT probes | `lang/usdt/` (`usdt_calls.bt`, `ruby_probes_on.rb`) | right on the fixture; no real project measured |
| Python C extensions | Yes | stripped wheels have no symbols; names come from the module's `PyMethodDef` tables | `lang/c_ext/` (`boundary.bt`, `ext_methods.py`) | 4 of 4 boundary edges on the fixture; psycopg2 (stripped) named through its tables |
| PHP (mod_php) | Yes | the interpreter runs every function; official images build without USDT probes | `lang/php/` (`php_offsets.py`, read by `optum-observe --php`: each build's offsets from its own installed headers; `optum made-by`: the routed handler, the first of the program's own frames below a known router's dispatch frame: WordPress REST, EspoCRM, Laravel, Symfony (and Drupal), Slim 4, CodeIgniter 4, or a company's own by `--php-dispatcher Class::method`) | fixture `observe-made-by-php` 6 of 6 (`tools/lab/check_made_by_php.sh`: own router, a plain query and a prepared statement, an unrouted script); test company: WooCommerce endpoint to handler to tables; EspoCRM 402 of 402 contact lookups joined from the Python caller to `sql:contact` |
| n8n flows (a tool, not a language) | Yes | every HTTP step runs the same JavaScript, so no stack names the step | `optum made-by --n8n`: n8n's own event log (step started/finished), only those lines copied | test company: the orders flow's 6 steps, every request credited, all on the static graph's step edges |
| Go (made-by) | A thin one, for `net/http`'s client | requests are written from the connection's goroutine | `bpf/made_by.bpf.c` (`go_round_trip`, `go_request_write`, `go_tls_write`), `--native` | fixture `observe-made-by-go` 4 of 4 (plain and TLS) |
| Node addons, .NET | Not built | N-API addons would reuse the Python-extension approach | | open |

Each language dir holds a probe (`*.bt`, bpftrace today) and a converter (`*_to_trace.py`) to Optum's
trace format. Both are prototypes: the step after is moving them into `optum-observe` (C++), per the
rule that analysis lives in the C++ core.

## What is retired

The made-by prototype (bpftrace probes `Core/observe/made_by/*.bt`, `tools/lab/made_by_probe.sh`, and
the Python converter `made_by_to_trace.py` with its n8n and PHP layers) is retired: everything it
did is in `optum-observe --made-by` and `optum made-by`, checked fixture by fixture and on the test
company before it went.


The per-language tracers (`Core/tracers/python_trace.py`, `js_profile_trace.py`) are retired: the
plateau loop's ground truth is the observer's calls layer (`optum-observe --calls`: Python and
JavaScript call counts, in C++; the same edges and counts as the bpftrace probes it replaced, on
the verify samples, boltons, chalk and commander.js). CI's verify checks read traces the observer
recorded in the lab (`tools/lab/record_verify_traces.sh`), since CI has no root. The static
frontends stay: the observer sees only code that runs, and how much of a codebase the tests reach
was measured to vary (jansson 99.6% of the compiler's edges, libyaml 70.5%). Still bpftrace: the
native, USDT and C-extension call probes (`lang/native`, `lang/usdt`, `lang/c_ext`).

## Faster monitoring and graphing: what is measured

Measured (the plateau note, lab VM, same test suite in both runs):

| Repo | Observer | Python tracer |
|---|---|---|
| attrs | 68 s | 411 s |
| marshmallow | 10 s | 53 s |
| pyparsing | 6 s | 20 s |
| boltons | 12 s | 51 s |
| click | 50 s | 259 s |
| more-itertools | 11 min | 1 h 42 min |

So for Python test suites the observer's run was 3x to 9x quicker than the tracer's.

**Not measured, so not claimed:**
- Overhead against an uninstrumented run (the table compares two instrumented runs). Proposal: run
  each suite three times plain, under the observer, and under the tracer on the same VM, and report
  wall time and CPU time with the spread.
- Overhead on request latency for a live service, or events lost under load. Proposal: a load
  generator against the test company's shop with and without `optum-observe`, reporting p50 and p99
  latency and the `stats` line's drops.
- JavaScript speed: `--jitless` slows runs (marked's suite took 19 minutes) but no run of the profiler
  was timed against it.
- Ruby's empty-TracePoint hook cost and Java's `DTraceMethodProbes` cost on a real suite.
- Time to build the graph from the observer's data (the converters were not timed separately).

## Layout map (2026-11-30 restructure)

| Was | Is |
|---|---|
| `testco/observe/ebpf/made_by*.bt`, `made_by_stack.bt.in`, `made_by_to_trace.py` | `Core/observe/made_by/`, then retired (December 2026): `optum-observe --made-by`, `optum made-by` |
| `testco/observe/ebpf/py_calls*` | `Core/observe/lang/python/` |
| `testco/observe/ebpf/js_calls*`, `tools/lab/v8_offsets.py` | `Core/observe/lang/js/`, then `optum-observe --calls` (December 2026) |
| `testco/observe/ebpf/usdt_calls*`, `ruby_probes_on.rb` | `Core/observe/lang/usdt/` |
| `testco/observe/ebpf/native_calls*` | `Core/observe/lang/native/` |
| `testco/observe/ebpf/boundary*`, `ext_methods.py` | `Core/observe/lang/c_ext/` |

Left in `testco/observe/ebpf/` because they are about the test company's scenarios, not the observer:
`to_recordings.py`, `score_tls.py`, `tls_capture.bt`, `observe_cmd.py`, `run_named.py`. The lab
scripts (`tools/lab/*.sh`) stay where they are and point at the new paths.

## The Node preload (optional, applied by the customer)

Made-by credits a `fetch` call to its caller with no change to the program, from the order the calls
were made in. That is exact for one call at a time, but calls overlapping across several servers can
be crossed: on the overlapping fixture (`tests/fixtures/observe-made-by-preload`), 2 of 8 were right.
`Core/observe/lang/js/optum_node_preload.js` makes it exact (8 of 8). The customer adds it to a
service's start; Optum doesn't install it:

```sh
NODE_OPTIONS="--require /opt/optum/optum_node_preload.js" node service.js
```

It wraps `fetch` to note its caller (function, file, line, column) and, at undici's own
`undici:client:sendHeaders` channel, just before the request is written, writes
`OPTUM-MADEBY1 <local port> <caller>` to `/dev/null`. The kernel observer reads that write and joins
it to the request on the same thread and socket. It stores and sends nothing, carries no request data,
and never stands in a request's way. Tested on Node 20 and on Node 22 (Alpine).

