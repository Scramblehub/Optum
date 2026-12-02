#pragma once
// optum made-by: who made each request, from the observer's made-by events (optum-observe --made-by,
// Core/observe/made_by.hpp), as edges from the function that made it to what it reached, and from each
// HTTP endpoint to the function that handled it on the server (docs/observer-architecture.md, layer 2):
//
//   py:client.push_order -> http:127.0.0.1:8901/api/invoices      sends_to
//   py:client.record_order -> sql:orders                          writes
//   http:127.0.0.1:8901/api/invoices -> js:service.js#handleInvoice  triggers
//
// Node ids as Optum's graph names them (docs/ir.md), so the edges join the static graph's.
//
// The maker of a request, first found of:
//   the writing stack        the nearest frame that is the program's own (under the root, outside
//                            node_modules, site-packages and vendor)
//   PHP's routed handler     the first of the program's own frames below a known router's dispatch frame
//                            (WordPress REST, EspoCRM, Laravel, Symfony, Slim, CodeIgniter, or a company's
//                            own: --php-dispatcher), for every write of that request
//   asyncio's task creator   Python: the stack that created the task running at the write
//   the Node preload         its marker's caller, for the socket's local port
//   n8n's running step       from n8n's own event log (--n8n PID=LOG, --clock)
//   fetch's call             Node: the next unmatched fetch() call (the stack at its URL parse)
//   keep-alive reuse         Node: the stack at the socket handle's latest uv_ref before the write
//   the connecting stack     the stack at connect
//   the socket's creation    Node: the stack where the socket's libuv handle was made
// The handler: the function writing the response on the mirrored connection, the n-th response
// answering the n-th request.

#include <cstdint>
#include <istream>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace optum {

struct MadeByOptions {
  std::string root;                  // the program's own code (required)
  std::string v8_logs;               // Node: a directory of V8 code logs, v8-<pid>.log (node --log-code)
  std::string graph;                 // the static graph of the same code (names JavaScript functions; n8n steps)
  std::string deployment;            // names a server by its port when the Host header wasn't captured
  std::vector<std::string> n8n;      // PID=EVENTLOG: an n8n process and its event log
  std::optional<int> php_build;      // PHP: only the processes of this build (the order of --php)
  std::vector<std::string> php_dispatchers;  // PHP: a company's own routers' dispatch frames, Class::method
  double clock = 0;                  // wall clock minus the observer's monotonic clock, in seconds (n8n)
};

struct MadeByResult {
  nlohmann::json report;  // {"observed_by", "stats", "edges": [{from, to, kind, count}], "unattributed"}
  nlohmann::json ir;      // the same edges as an Optum graph, to merge with the static one
};

// events: JSON lines from optum-observe (other kinds are skipped). Throws IrError on unreadable input.
MadeByResult made_by(std::istream& events, const MadeByOptions& o);

// The PHP layer's routers: where a known router's dispatch frame is in a stack (innermost first, each
// frame's Class::function, "" when unknown), or -1. The handler is the first of the program's own
// frames below it. Known: WordPress REST, EspoCRM, Laravel, Symfony (and Drupal), Slim 4,
// CodeIgniter 4; a company's own through extra (--php-dispatcher).
int php_dispatcher_at(const std::vector<std::string>& names, const std::vector<std::string>& extra);

}  // namespace optum
