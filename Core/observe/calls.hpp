// optum-observe's calls layer (bpf/calls.bpf.c): which function called which, counted in the kernel.
// Loaded with --calls. Its lines, beside the other layers':
//
//   {"kind":"calls.py_code","code":..,"line":..,"flags":..,"file":"...","qual":"..."}   each code object, once
//   {"kind":"calls.py_type","tp":..,"name":"..."}                                       each constructed type
//   {"kind":"calls.py","pcode":..,"pline":..,"offset":..,"code":..,"line":..,"tp":..,"start":0|1,"count":..}
//                                                                                       at the end: the counts
//   {"kind":"calls.js","pid":..,"caller":..,"callee":..,"count":..}               at the end: Node's counts
//                                                                                       (SharedFunctionInfos; named from V8's code log)
//   {"kind":"calls.stats","counted":..,"not_counted_map_full":..,"dropped_ring_full":..}
//
// Converted to an Optum trace by the language's own adapter (Core/observe/lang/python/py_calls_to_trace.py:
// it needs the same Python's bytecode to tell a call instruction).
#pragma once

#include <bpf/libbpf.h>

#include <cstdint>
#include <string>
#include <vector>

namespace optum_observe {

struct CallsOptions {
  std::vector<std::string> comms;
  std::vector<uint64_t> cgroups;
  std::vector<std::string> python;  // files holding CPython 3.12's _PyEval_EvalFrameDefault
  std::vector<std::string> node;    // Node binaries (official builds), run with --jitless
};

bool calls_start(const CallsOptions& o, ring_buffer** rb);
void calls_scope_pid(uint32_t pid);  // a command's process: it and what it forks are in scope
void calls_dump();                   // the counts and stats, as lines on standard output
void calls_stop();

}  // namespace optum_observe
