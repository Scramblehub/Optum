# Plan: observing from the kernel (eBPF), and reading binaries

*Draft of 2026-11-23. What endpoint-security and anti-cheat tools do (watch a program from below it),
done Optum's way: read-only, scoped, reversible, and the customer's to grant. The layered design it
grew into (kernel observer, made-by, thin per-language tools) is in
[observer-architecture.md](../observer-architecture.md).*

## What it closes

| Gap today | What kernel observation gives |
|---|---|
| HTTPS needs a proxy with a certificate the client trusts; pinned clients can't be recorded | **probes on the TLS library inside the process** (OpenSSL `SSL_write`/`SSL_read`, GnuTLS, Go's `crypto/tls`) see each request before encryption: no proxy, no certificate, pinning irrelevant |
| when one client runs several components, Optum guesses which one called | **every call carries its process, binary and container:** attribution is exact |
| only HTTP-shaped traffic | **any protocol:** database wire protocols (Postgres, MySQL), gRPC (HTTP/2), message queues, raw TCP |
| run-time code paths only for Python and JS (the tracers) | **probes on functions in binaries** (C, C++, Rust, Go, with symbols), and on interpreters' USDT probes |
| unlisted work: cron jobs, exports to files, scripts nobody declared | **process starts, file writes, outgoing connections:** what runs, when, and what it touches |

## How it differs from anti-cheat

Anti-cheat installs a kernel driver with full control of the machine: invisible, hard to remove, and
able to crash it. That's the opposite of what [access-and-permissions.md](access-and-permissions.md)
requires (small, visible, temporary, reversible). So:
- **eBPF, never a kernel module.** The kernel verifies each program before loading it; it can't crash
  the machine; it detaches instantly.
- **On the customer's own servers only, deployed by their IT,** with the narrowest capabilities
  (`CAP_BPF`, `CAP_PERFMON`), not a root shell for Optum. Never on personal devices. Staff machines
  only through the customer's device management, and only if a real run shows the need.
- **Default-deny scope:** only the listed processes or containers, only the listed hosts and ports.
  Filtered in the kernel, so nothing else is even copied out.
- **Pseudonymised before anything is written:** the recorder's rules (`testco/observe/record.py`)
  apply to every captured payload. No keystrokes, no screens, no file contents beyond the scoped ones.
- **Limits on cost:** a ring buffer with a size cap, sampling for busy paths, and the overhead
  measured and reported.
- **Audited, with a kill switch:** every attach and detach is in the audit chain, and one command
  detaches everything.
- **Statically reading binaries** (decompiling, as reverse-engineering tools do) stays limited to code
  the customer owns or is licensed to analyse ([ip-clean-room.md](ip-clean-room.md)). Never a vendor's
  product.

## What it produces

**The same recording lines the proxy writes**, so `optum infer` and `optum model` work unchanged.
Each line adds a `process` field (binary, pid, container), which the model uses instead of the
deployment's guesses. Function-probe traces use the tracers' existing format.

## Building it

- **The eBPF programs in C** (eBPF requires it), compiled once with CO-RE. BTF makes one build run on
  any recent kernel; this machine has it (Linux 7.0, `/sys/kernel/btf/vmlinux`).
- **The loader and the user-space side in C++,** in the core, as `optum observe`. It's a tracer the
  core ships, like the Python and JS tracers.
- **Probes:**
  - uprobes on the TLS libraries;
  - `connect`/`sendmsg` for plaintext protocols;
  - `execve` and file opens, for unlisted jobs;
  - uprobes on named functions in binaries.

## The prototype, and how it's scored

The Stripe and Shopify scenarios are already recorded by the egress proxy: that's the answer key.
1. **Run a scenario again with `optum observe` attached,** probing OpenSSL in the scenario's Python
   process, *without* the proxy.
2. **Score the kernel capture against the proxy's recording of the same calls:**
   - recall: every call seen;
   - fidelity: method, path, body and status the same;
   - attribution: the right process;
   - overhead: added latency;
   - drops: lost events.
3. **Then the test company's own containers:**
   - plaintext HTTP, via `sendmsg`;
   - its Postgres traffic (wire protocol), for the owned services' database reads and writes;
   - its cron-like jobs (the lists service's 10-minute sweep, found from `execve` and timing alone).

**What it needs from you:** loading eBPF needs root on this machine (unprivileged eBPF is disabled, as
it should be). You'd run the one privileged step: either `sudo` for the drill, or grant the observer
binary `CAP_BPF` and `CAP_PERFMON` once with `setcap`. `bpftrace` would speed up the first prototype
(`sudo apt install bpftrace`). It isn't installed.

## Prototype result (2026-11-23)

Stripe scenario B, run under the process name `optumscenario`, with `tls_capture.bt`
(`testco/observe/ebpf/`) probing OpenSSL's `SSL_write`/`SSL_read` and their `_ex` variants inside the
process. It was scored against the egress proxy's recording of the same calls
(`testco/observe/ebpf/score_tls.py`).

| Measure | Result |
|---|---|
| calls the proxy recorded, seen by the probe in the same order | **36 of 36** |
| the same status | **36 of 36** |
| calls the probe saw that the proxy didn't | **2:** exactly the scenario's two calls made *around* the proxy (a customer edited, a price renamed: another integration, or a person going to the tool directly) |
| processes copied out | **1:** the scoped process, nothing else on the machine |
| secrets left in the redacted lines | **none:** the plaintext capture was turned into recording lines by the recorder's own rules, then deleted |

So the probe sees what the proxy sees, the same calls in the same order with the same answers, plus
what goes around the proxy. And it needs no certificate.

**The prototype's limits:** bpftrace copies at most 200 bytes of each buffer, so request lines,
headers and statuses are whole but bodies are cut. The C++ `optum observe` with a ring buffer is what
carries whole bodies.

**Next:**
- `optum observe`: libbpf CO-RE, a ring buffer, whole bodies;
- the test company's containers: plaintext HTTP via `sendmsg`, Postgres wire traffic;
- process starts, for unlisted jobs.

## Limits to expect

- **Statically linked TLS** (Go binaries, some Rust) needs probes on that binary's own functions,
  found by symbol or signature.
- **JIT-compiled code** (Java, .NET, V8) has no stable function addresses. Use the runtime's own
  probes (USDT, JVMTI) or stay at the TLS and syscall level.
- **Linux only at first.** Windows' equivalent is ETW, macOS's the Endpoint Security framework; later,
  if customers need them.
- **Kernel versions:** CO-RE needs BTF, standard on current distributions but not on very old ones.
  The fallback is the proxy.
