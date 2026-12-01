// Optum's Node preload: makes the kernel observer's credit for fetch() exact. Optional, and applied
// by the customer (it is not installed by Optum): add it to the service's start, e.g.
//
//     NODE_OPTIONS="--require /opt/optum/optum_node_preload.js"
//
// Without it, made-by credits each fetch to its caller from the order of the calls, which can go
// wrong when calls to several servers overlap (docs/observer-architecture.md). With it, each request
// is credited exactly.
//
// What it does: fetch() is wrapped so that its caller (function, file, line, column: from the call
// stack, nothing else) is kept for the duration of the call (AsyncLocalStorage). undici, which runs
// fetch, announces each request it creates and the socket each is about to be written to (its own
// diagnostics channels, undici:request:create and undici:client:sendHeaders). Just before the write,
// the preload writes one line to /dev/null:
//
//     OPTUM-MADEBY1 <socket's local port> <function> <file>:<line>:<column>
//
// /dev/null discards it; the kernel observer, which sees every write a process makes, reads it, and
// joins it to the request written next on that socket. Nothing is stored or sent anywhere, no request
// data (URL, headers, body) is in it, and the program's behaviour is unchanged: if anything here
// fails, the request goes ahead as it would have.
"use strict";
const { AsyncLocalStorage } = require("node:async_hooks");
const dc = require("node:diagnostics_channel");
const fs = require("node:fs");

const caller = new AsyncLocalStorage();
const callerOf = new WeakMap(); // undici's request -> its caller
let fd = -1;
try {
  fd = fs.openSync(process.env.OPTUM_PRELOAD_OUT || "/dev/null", "w");
} catch {
  fd = -1;
}

function callSite() {
  // The first frame outside this file and Node's own code: who called fetch.
  const prep = Error.prepareStackTrace;
  const limit = Error.stackTraceLimit;
  try {
    Error.stackTraceLimit = 12;
    Error.prepareStackTrace = (_, sites) => sites;
    const holder = {};
    Error.captureStackTrace(holder, callSite);
    for (const s of holder.stack) {
      const file = s.getFileName();
      if (!file || file === __filename || file.startsWith("node:")) continue;
      const name = (s.getFunctionName() || "").replace(/\s+/g, "") || "(anonymous)";
      return `${name} ${file}:${s.getLineNumber()}:${s.getColumnNumber()}`;
    }
  } catch {
    // fall through: no caller
  } finally {
    Error.prepareStackTrace = prep;
    Error.stackTraceLimit = limit;
  }
  return null;
}

if (typeof globalThis.fetch === "function" && fd >= 0) {
  const original = globalThis.fetch;
  const wrapped = function fetch(...args) {
    const site = callSite();
    return site ? caller.run(site, () => Reflect.apply(original, this, args)) : Reflect.apply(original, this, args);
  };
  Object.defineProperty(globalThis, "fetch", { value: wrapped, writable: true, configurable: true, enumerable: false });

  dc.subscribe("undici:request:create", ({ request }) => {
    const site = caller.getStore();
    if (site) callerOf.set(request, site);
  });
  dc.subscribe("undici:client:sendHeaders", ({ request, socket }) => {
    const site = callerOf.get(request);
    if (!site || !socket || !socket.localPort) return;
    try {
      fs.writeSync(fd, `OPTUM-MADEBY1 ${socket.localPort} ${site}\n`);
    } catch {
      // never in the request's way
    }
  });
}
