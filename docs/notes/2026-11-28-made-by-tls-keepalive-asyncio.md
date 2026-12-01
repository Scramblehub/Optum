# Made-by: TLS, Node keep-alive, Python asyncio

*2026-11-28. Three limits of the made-by probe ([plan](../plans/multi-language-observer.md), step 1), each with a
fixture and a lab check: `tools/lab/check_made_by_more.sh tls|keepalive|asyncio` (the original
`check_made_by.sh` still passes 3 of 3). Probes are opt-in appendices of `made_by.bt`, stamped in by
`tools/lab/made_by_probe.sh`: `made_by_keepalive.bt` (always), `made_by_tls.bt` (`MADE_BY_TLS=1`),
`made_by_asyncio.bt` (`MADE_BY_ASYNCIO=1`).*

## TLS

Plaintext is read at `SSL_write(ssl, buf, n)` and `SSL_write_ex` (uprobes on the system `libssl.so.3`, which
Python's `ssl` module (`SSL_write_ex`) and libpq (`SSL_write`) use, and on the node binary's own exported
`SSL_write`). The same HTTP / Postgres test and the same stack recording as for a plaintext socket.
Two things the plaintext path did not need:

- **The descriptor** (Node writes from the event loop, so its crediting goes through the socket): SSL_write only
  fills OpenSSL's buffer; the next write system call on that thread, on a connected socket, carries the
  ciphertext, and its descriptor is bound to the record (`@sslpend`, `@sslfd`).
- **Failed attempts**: Node calls SSL_write before the handshake is done and again when it retries; those
  calls return <= 0 and send nothing. A uretprobe marks them (`@sslfail`) and the converter drops them
  (`tls_retries_dropped`); without that, a three-request run showed five records.

Check (`observe-made-by-tls`): Python `urllib` over HTTPS and psycopg2 with `sslmode=require` (the VM's
Postgres, snakeoil certificate), Node `https` on a keep-alive agent, a self-signed local HTTPS server: 3 of 3
edges, `py:client.push_order -> http:127.0.0.1:9111/api/invoices`, `py:client.record_order -> sql:orders`,
`js:node_client.js#postInvoice -> http:127.0.0.1:9111/ledger` (3 each).

Not covered: a TLS library other than OpenSSL (BoringSSL in Go and Chrome, GnuTLS, NSS, Java's JSSE, Go's
crypto/tls: different symbols or none), a binary that links OpenSSL statically and strips it (Python
from other distributions, other Node builds: the symbol must be found), and psycopg2-binary / other wheels that
bundle their own libssl (the uprobe needs that library's path). HTTP/2 over TLS (frames, not request lines).
Reading the *response* plaintext would need SSL_read, not done.

## Node keep-alive

`Agent.addRequest` hands a request to an idle pooled socket synchronously, inside `http.request()`, under
the caller: `reuseSocket()` calls `socket.ref()`, which is `HandleWrap::Ref` -> `uv_ref(handle)`. The probe
records the stack at `uv_ref` for connected handles (keyed by handle and time); the request is written later
(`process.nextTick`) to the same handle, so the converter credits a write that has none of the program's
frames to the handle's latest `uv_ref` stack before it, else (the first request) the stack that created the
socket, as before. Check (`observe-made-by-keepalive`): three functions alternate on one pooled socket, 3 of 3
edges (baseline before the hook: 1 of 3, every request credited to the first function).

Remaining: a request made while the pool has no idle socket and `maxSockets` is reached waits in the agent's
queue (`agent.requests`), and is given a socket later by the `'free'` event in the event loop. Nothing in
C++ or the kernel runs synchronously with that `http.request()` call (the constructor is JavaScript up to
the queue push), so it is credited to the creator of the socket it ends up on. With the default
`maxSockets` (Infinity) a request with no idle socket opens a new one, which is credited correctly. Seeing
queued requests would need the JavaScript-level call itself: a V8 inspector / `--cpu-prof`-style hook, or
`NODE_OPTIONS=--require` of a tiny wrapper (against the observer-without-help principle).

## Python asyncio

Two separate findings. (1) A coroutine that writes itself (`writer.write` under its frame) is on the stack
as for any code, and works. (2) The event loop's driver is on every task's stack: `<module>` -> `asyncio.run`
-> `run_forever` -> `_run_once` -> `Handle._run` -> the task. A write by a library's task (aiohttp-style:
the request is written from a task the library creates) therefore showed the program's own `<module>` as
the nearest own frame, so everything was credited to the module, not to a function. The converter now stops
at `Handle._run`.

The coroutine that asked is found through the task's creation: `Task.__init__` (C) calls
`loop.call_soon(first_step, context=task_context)`, a Python function entered from C, so the probe at
`_PyEval_EvalFrameDefault` entry sees it with the thread's current frame still the creator's
(`loop.create_task`) and its whole chain of coroutines (3.12 coroutine frames link through the awaiting
coroutines). That stack is kept by the task's contextvars `Context` (own per task, equal to
`tstate->context` whenever the task runs), and each write records the current `tstate->context`
(`@wctx`). A write with none of the program's frames is credited to the creator of the task that wrote it.
CPython 3.12 offsets, checked with ctypes: `context` is the third local slot of `call_soon` (frame + 88),
`tstate->context` is at +208. Check (`observe-made-by-asyncio`): direct streams write, plus a pooled client
"library" (under site-packages) that writes every request from a task it creates on a reused connection:
3 of 3 edges (baseline: all five requests credited to the module that runs the loop).

Remaining: tasks not created through `loop.create_task` (`asyncio.Task(...)` called directly; the task
group case goes through `create_task` and works in theory, untested); work handed over through a queue
(a worker task that `put`s/`get`s requests: no stack relation between the producer and the writer exists;
it would need the producer's frame at `Queue.put`, a second hook plus a way to tie the item to the write);
callbacks scheduled with `call_soon(writer.write, ...)` (the callback's creator would be the thing to
record, at `call_soon` in general, not just for tasks); a task nested under a library task (the creator
chain of a task created by a library task has no own frames: credit would need walking to *its* creator,
chained through contexts, not done). Python 3.12 only (offsets).

## Also found

`str()` in bpftrace cuts at 64 bytes (`BPFTRACE_STRLEN`): a code object's file name longer than that (a
fixture two directories deeper than the first one) lost its `.py` and nothing was credited. The Python probe
now asks for 128 (`made_by_stack.bt.in`), which only takes effect when bpftrace runs with
`BPFTRACE_STRLEN=128` (the new check does; `check_made_by.sh` still uses the default, which is fine for its
short paths). A real deployment needs the variable set, or a converter that tolerates truncated paths.
