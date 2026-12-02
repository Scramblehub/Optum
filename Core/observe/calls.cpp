// optum-observe's calls layer: the loader for bpf/calls.bpf.c (calls.hpp).
#include "calls.hpp"

#include <bpf/bpf.h>
#include <sys/stat.h>

#include <cstring>
#include <iostream>

#include <nlohmann/json.hpp>

#include "bpf/calls_config.h"
#include "calls.skel.h"
#include "made_by.hpp"  // v8_offsets

namespace optum_observe {
namespace {

calls_bpf* skel = nullptr;
std::vector<bpf_link*> links;

struct PyCall {  // as calls.bpf.c lays it out
  uint64_t pcode;
  int64_t offset;
  uint64_t code, tp;
  int32_t pline, line;
  uint32_t start, pad;
};
struct JsCall {
  uint64_t caller, callee;
  uint32_t pid, pad;
};
struct PyCode {
  uint32_t kind, flags;
  uint64_t code;
  int32_t line, pad;
  char file[160];
  char qual[128];
};
struct PyType {
  uint32_t kind, pad;
  uint64_t tp;
  char name[128];
};

int on_event(void*, void* data, size_t size) {
  using nlohmann::json;
  const uint32_t kind = *static_cast<const uint32_t*>(data);
  if (kind == 1 && size >= sizeof(PyCode)) {
    const auto& e = *static_cast<const PyCode*>(data);
    std::cout << json({{"kind", "calls.py_code"}, {"code", e.code}, {"line", e.line}, {"flags", e.flags},
                       {"file", std::string(e.file, strnlen(e.file, sizeof e.file))}, {"qual", std::string(e.qual, strnlen(e.qual, sizeof e.qual))}})
                     .dump(-1, ' ', false, json::error_handler_t::replace)
              << "\n";
  } else if (kind == 2 && size >= sizeof(PyType)) {
    const auto& e = *static_cast<const PyType*>(data);
    std::cout << json({{"kind", "calls.py_type"}, {"tp", e.tp}, {"name", std::string(e.name, strnlen(e.name, sizeof e.name))}})
                     .dump(-1, ' ', false, json::error_handler_t::replace)
              << "\n";
  }
  return 0;
}

}  // namespace

bool calls_start(const CallsOptions& o, ring_buffer** rb) {
  skel = calls_bpf__open();
  if (!skel) {
    std::cerr << "optum-observe: couldn't open the calls programs\n";
    return false;
  }
  // CPython 3.12 (x86-64), measured with /proc/self/mem.
  auto& c = skel->rodata->cfg;
  c.py_tstate_cframe = 56, c.py_cframe_current = 0;
  c.py_frame_code = 0, c.py_frame_prev_instr = 56, c.py_frame_localsplus = 72;
  c.py_code_flags = 48, c.py_code_firstlineno = 68, c.py_code_name = 120, c.py_code_filename = 112, c.py_code_qualname = 128,
  c.py_code_adaptive = 192;
  c.py_unicode_length = 16, c.py_unicode_data = 40, c.py_object_type = 8;
  c.py_type_name = 24, c.py_type_flags = 168, c.py_heaptype_qualname = 872;
  if (calls_bpf__load(skel) != 0) {
    std::cerr << "optum-observe: couldn't load the calls programs (" << strerror(errno) << ")\n";
    return false;
  }
  const uint8_t one = 1;
  for (const auto& name : o.comms) {
    char key[16] = {};
    strncpy(key, name.c_str(), sizeof key - 1);
    bpf_map__update_elem(skel->maps.calls_scope_comm, key, sizeof key, &one, sizeof one, BPF_ANY);
  }
  for (uint64_t id : o.cgroups) bpf_map__update_elem(skel->maps.calls_scope_cgroup, &id, sizeof id, &one, sizeof one, BPF_ANY);
  if (bpf_link* l = bpf_program__attach(skel->progs.calls_fork)) links.push_back(l);
  else std::cerr << "optum-observe: calls: couldn't follow forks\n";
  for (const auto& py : o.python) {
    struct stat st {};
    if (::stat(py.c_str(), &st) != 0) {
      std::cerr << "optum-observe: calls: no Python at " << py << "\n";
      continue;
    }
    LIBBPF_OPTS(bpf_uprobe_opts, uo, .func_name = "_PyEval_EvalFrameDefault");
    bpf_link* u = bpf_program__attach_uprobe_opts(skel->progs.py_eval, -1, py.c_str(), 0, &uo);
    if (!u) std::cerr << "optum-observe: calls: couldn't probe Python's frame evaluation in " << py << "\n";
    else links.push_back(u), std::cerr << "optum-observe: calls: Python calls from " << py << "\n";
  }
  uint32_t build = 0;
  for (const auto& node : o.node) {
    const auto off = v8_offsets(node);
    if (off.empty() || build >= CALLS_JS_BUILDS) {
      std::cerr << "optum-observe: calls: no V8 metadata in " << node << "\n";
      continue;
    }
    calls_js_build jb{off["fp_function"].get<int>(), off["fp_context"].get<int>(), off["shared"].get<int>(),
                      off["function_data"].get<int>(), off["heap_object_tag"].get<int>(), 0};
    bpf_map__update_elem(skel->maps.calls_js_builds, &build, sizeof build, &jb, sizeof jb, BPF_ANY);
    LIBBPF_OPTS(bpf_uprobe_opts, uo, .bpf_cookie = build, .func_name = "Builtins_InterpreterEntryTrampoline");
    bpf_link* u = bpf_program__attach_uprobe_opts(skel->progs.js_call, -1, node.c_str(), 0, &uo);
    if (!u) std::cerr << "optum-observe: calls: couldn't probe V8's interpreter entry in " << node << "\n";
    else links.push_back(u), std::cerr << "optum-observe: calls: JavaScript calls from " << node << " (run it with --jitless)\n";
    ++build;
  }
  const int fd = bpf_map__fd(skel->maps.calls_events);
  if (*rb) return ring_buffer__add(*rb, fd, on_event, nullptr) == 0;
  return (*rb = ring_buffer__new(fd, on_event, nullptr, nullptr)) != nullptr;
}

void calls_scope_pid(uint32_t pid) {
  const uint8_t one = 1;
  if (skel) bpf_map__update_elem(skel->maps.calls_scope_pid, &pid, sizeof pid, &one, sizeof one, BPF_ANY);
}

void calls_dump() {
  using nlohmann::json;
  if (!skel) return;
  PyCall k{}, next{};
  bool first = true;
  while (bpf_map__get_next_key(skel->maps.py_calls, first ? nullptr : &k, &next, sizeof next) == 0) {
    first = false;
    k = next;
    uint64_t n = 0;
    if (bpf_map__lookup_elem(skel->maps.py_calls, &k, sizeof k, &n, sizeof n, 0) != 0) continue;
    std::cout << json({{"kind", "calls.py"}, {"pcode", k.pcode}, {"pline", k.pline}, {"offset", k.offset}, {"code", k.code},
                       {"line", k.line}, {"tp", k.tp}, {"start", k.start}, {"count", n}})
                     .dump()
              << "\n";
  }
  JsCall j{}, jn{};
  first = true;
  while (bpf_map__get_next_key(skel->maps.js_calls, first ? nullptr : &j, &jn, sizeof jn) == 0) {
    first = false;
    j = jn;
    uint64_t n = 0;
    if (bpf_map__lookup_elem(skel->maps.js_calls, &j, sizeof j, &n, sizeof n, 0) != 0) continue;
    std::cout << json({{"kind", "calls.js"}, {"pid", j.pid}, {"caller", j.caller}, {"callee", j.callee}, {"count", n}}).dump() << "\n";
  }
  uint64_t v[3] = {};
  for (uint32_t i = 0; i < 3; ++i) bpf_map__lookup_elem(skel->maps.calls_stats, &i, sizeof i, &v[i], sizeof v[i], 0);
  std::cout << json({{"kind", "calls.stats"}, {"dropped_ring_full", v[0]}, {"counted", v[1]}, {"not_counted_map_full", v[2]}}).dump() << "\n";
}

void calls_stop() {
  for (auto* l : links) bpf_link__destroy(l);
  links.clear();
  if (skel) calls_bpf__destroy(skel);
  skel = nullptr;
}

}  // namespace optum_observe
