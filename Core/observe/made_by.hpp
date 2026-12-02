// optum-observe's made-by layer (bpf/made_by.bpf.c): who made each request, in the program's own
// language. Loaded only with --made-by; its events go out as JSON lines beside layer 1's:
//
//   {"kind":"made_by.write","lang":"py","pid":..,"tid":..,"ns":..,"fd":..,"local":[addr,port],
//    "remote":[addr,port],"ctx":..,"stack":[addr,...],"bytes":"<base64>"}
//   {"kind":"made_by.connect","lang":"py","pid":..,"tid":..,"ns":..,"fd":..,"remote":[addr,port],"stack":[...],
//    "handle":..}  (Node: the libuv handle connected, or 0)
//   {"kind":"made_by.tls","pid":..,"ns":..,"fd":..,"local":[..],"remote":[..],"failed":false}
//    (the connection of the TLS record written at ns, "tls":true: its ciphertext's write; or its failure)
//   {"kind":"made_by.stack","at":"handle|url|ref|task","lang":"js","pid":..,"tid":..,"ns":..,"key":..,"stack":[...]}
//    (Node: the stack where a socket's handle was made, at a URL parse, at a keep-alive socket's reuse;
//    Python asyncio, "task": the stack that created a task, key its contextvars Context)
//   {"kind":"made_by.name","lang":"py|php|native","pid":..,"addr":..,"name":"...","scope":"<PHP class>","file":"..."}
// A native frame is a return address; its name is the function holding it, its file the one the
// debug information declares it in.
// A PHP frame is its zend_function's address with the request's number in the top 16 bits; a PHP
// write's ctx is that number and build the PHP build's index (the order of --php).
//
// Addresses are IPv4 as the kernel keeps them (network order read as a little-endian number), ns the
// monotonic clock (bpf_ktime_get_ns), stack innermost first.
#pragma once

#include <bpf/libbpf.h>

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace optum_observe {

struct MadeByOptions {
  std::vector<std::string> comms;
  std::vector<uint64_t> cgroups;
  std::vector<std::string> python;  // files holding CPython 3.12's _PyEval_EvalFrameDefault
  std::vector<std::string> node;    // Node binaries (official builds: symbols and V8's v8dbg_* metadata)
  std::vector<nlohmann::json> php;  // PHP builds' offsets (Core/observe/lang/php/php_offsets.py), one each
  std::vector<std::string> libssl;  // OpenSSL libraries (SSL_write's plaintext); Node binaries are added
  std::vector<std::string> native;  // native programs (Go, C, C++, Rust) whose frames are named, from
                                    // their symbols and debug information; Go's TLS probed in each
};

// A Node binary's V8 offsets, from its own v8dbg_* metadata (what Core/observe/lang/js/v8_offsets.py
// reads): fp_function, fp_context, shared, function_data, heap_object_tag. Empty when it has none.
nlohmann::json v8_offsets(const std::string& binary);

// Loads and attaches the made-by programs and adds their ring buffer to rb (or makes rb when it is
// null). False, with the reason on standard error, when they can't be loaded.
bool made_by_start(const MadeByOptions& o, ring_buffer** rb);
nlohmann::json made_by_stats();
void made_by_stop();

}  // namespace optum_observe
