# Plan: calls across languages, from the observer

*Draft of 2026-11-28. Follows [the observer as ground truth](../notes/2026-11-25-observer-as-ground-truth.md):
calls inside Python, JavaScript, Ruby, Java and compiled code are observed from the kernel, each with
its own probe. This plan joins them where one language calls another.*

## The two kinds of boundary

1. **Inside one process.** Python calls into a C extension (numpy, a database driver, ctypes). Node
   calls a native addon. Java calls through JNI. C calls back into Python (a callback, `qsort`,
   `sorted(key=...)`).
2. **Between processes.** A Python script posts to a Node service, which queries Postgres; a Java
   service consumes a queue a Ruby job fills; a cron job writes a file another program reads. This
   is the common case in the companies Optum works for, and the one that matters most for replacing
   systems.

## The one capability everything rests on: "what is running on this thread now"

Each observer can already say which language-level function is running on a thread at a given
moment, from the kernel, without help from the process:

| Runtime | The current function, read at any probe on that thread |
|---|---|
| Python 3.12 | `tstate->cframe->current_frame` → its code object (the thread state is recorded per thread at each frame evaluation) |
| JavaScript (V8) | the frame-pointer walk to the nearest frame whose function has bytecode (as js_calls.bt does) |
| Java (HotSpot) | the top of the per-thread method stack the USDT probes keep |
| Ruby | the same, from its USDT probes |
| Native code | the function holding the instruction pointer, or the return address one frame up |

So **any event** (a syscall, a native function's entry, a socket write) can be tagged with "made by
function F", in whatever language F is.

## Between processes: the high-level observer joined to functions

The high-level observer already sees each HTTP exchange, SQL statement, file operation and
connection, with its process and script. The step is to tag each with the function that made it,
and to join the two ends of a connection:

1. **The caller.** At the socket write that carries an HTTP request, record the thread's current
   function (above): `py:orders.sync.push_order` made `POST /api/invoices`.
2. **The handler.** At the socket read that receives it, in the server process, the same:
   `js:routes/invoices.js#create` handled it.
3. **Joining the two ends.** Each connection is identified by its address pair (client address and
   port, server address and port), which the observer sees on both sides (connect on the client;
   accept and the socket's own addresses on the server). The same pair, at overlapping times, is one
   conversation.
4. **The edge in Optum's graph:** `py:...push_order → http:POST /api/invoices → js:...#create`. The
   graph's `http:` nodes already join code, workflows and tools that call the same endpoint; this
   adds the observed caller and the observed handler, across languages and machines.
5. **Databases the same way:** `sql:` statements tagged with the function that ran them. Files: the
   function that wrote a file, and the one in another program that read it.

**What it enables:** a replacement plan for one service sees exactly which functions in which other
programs depend on it. That's the cross-system workflow, observed rather than guessed.

## Inside one process: joining at the boundary

At a native function's entry, when its caller is the runtime itself (the return address is inside
libpython, node, libjvm or libruby), the logical caller is the runtime's current function (above):
`py:imaging.resize → c:_imaging.so#ImagingResample`. In the other direction, when a Python, JS, Ruby
or Java function starts and the native frames below it belong to an extension, the edge is
`c:ext.so#func → py:callback`, as well as the language-level edge the observers record now ("a call
made from C").

The node ids already tell the languages apart (`py:`, `js:`, `rb:`, `java:`, `c:`); the joined edges
carry `via: "native boundary"`, so they can be judged separately.

## Status (2026-11-29)

| Step | State | Check |
|---|---|---|
| 1. HTTP and SQL credited to the function that made them (Python, Node) | **done**: `made_by.bt`, since moved into `optum-observe --made-by`. Node's asynchronous writes are followed back to the stack that created the socket (`node::HandleWrap`'s constructor) | `tools/lab/check_made_by.sh` |
| 2. Requests joined to their handlers across processes | **done**: responses carry the handler's stack; both ends' socket addresses join request and response | the same check: 5 of 5 edges, `py → http → js` and `js → http → py` |
| 3. Native boundaries in a process (Python and a C extension) | **done**: `boundary.bt`, Python → C, C → C, C → Python | `tools/lab/check_boundary.sh`: 4 of 4 |
| 4. Into Optum's graph | **done**: `optum made-by --ir` (first `made_by_to_trace.py`) writes an observed graph; `optum merge` joins it with the static one | on the fixture, the observer adds both requests and both handlers the static frontends can't see |

Limits being worked on (a separate investigation): TLS (plaintext from `SSL_write` instead of the
socket), Node keep-alive (a pooled connection's later requests credited to the socket's creator), and
Python asyncio (writes made in the event loop).

Also found:
- **Packaged extensions are stripped.** psycopg2's `_psycopg` has no static symbols and no debug
  info, only 8 exported functions. Boundary edges into it need names from elsewhere: debug symbol
  packages (or debuginfod), or better, the Python name each C function is registered under (the
  module's `PyMethodDef` tables: name and function pointer).
- **Node addons** (N-API) work like Python extensions: the same entry/return stack, with the
  current JavaScript frame from the frame-pointer walk. Not yet built.

## Order of work

1. **Tag HTTP and SQL events with the calling function**, for Python and JavaScript first (the
   probes exist; the thread's current function needs one extra read at the socket event). Check on
   the test company: its Python scripts' CRM and shop calls, each attributed to the function that
   made it.
2. **Join client and server across processes** by the connection's address pair. Check: a Python
   client and a Node server in the lab VM, the edge `py:... → http:... → js:...` observed end to end.
3. **Native boundaries inside a process:** Python and a C extension first (a fixture with a callback
   in each direction), then a Node addon.
4. **Into Optum's graph:** observed cross-language edges merged with the static graph, labelled by
   how they were found.

Each step gets a fixture with known edges and a lab check, as the language observers have.
