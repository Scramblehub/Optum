// optum-observe's made-by layer: the loader for bpf/made_by.bpf.c (made_by.hpp).
#include "made_by.hpp"

#include <bpf/bpf.h>
#include <fcntl.h>
#include <gelf.h>
#include <libelf.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <sys/sysmacros.h>

#include <cstring>
#include <iostream>

#include "optum/dwarf.hpp"
#include "optum/elf.hpp"
#include "optum/ir.hpp"
#include "bpf/made_by_config.h"
#include "made_by.skel.h"

namespace optum_observe {
namespace {

constexpr int kFrames = 24, kBytes = 160, kNameLen = 128, kFileLen = 256;
enum : uint32_t { MB_WRITE = 1, MB_CONNECT = 2, MB_NAME = 3, MB_STACK = 4, MB_TLS = 5 };

struct Write {  // as made_by.bpf.c lays it out
  uint32_t kind, lang, pid, tid;
  uint64_t ns, fd, ctx;
  uint32_t la, ra;
  uint16_t lp, rp;
  uint32_t nframes, nbytes;
  uint32_t build, tls;
  uint64_t frames[kFrames];
  uint8_t bytes[kBytes];
};
struct Connect {
  uint32_t kind, lang, pid, tid;
  uint64_t ns, fd, handle;
  uint32_t addr;
  uint16_t port, pad;
  uint32_t nframes, pad2;
  uint64_t frames[kFrames];
};
struct Tls {
  uint32_t kind, pid;
  uint64_t ns, fd;
  uint32_t la, ra;
  uint16_t lp, rp;
  uint32_t failed;
};
struct Stack {
  uint32_t kind, lang, pid, tid;
  uint64_t ns, key;
  uint32_t at, nframes;
  uint64_t frames[kFrames];
};
struct Name {
  uint32_t kind, lang, pid, pad;
  uint64_t addr;
  char name[kNameLen];
  char scope[kNameLen];
  char file[kFileLen];
};

made_by_bpf* skel = nullptr;
std::vector<bpf_link*> links;
uint64_t writes = 0, connects = 0, names = 0, stacks = 0;

const char* lang_name(uint32_t l) {
  switch (l) {
    case 1: return "py";
    case 2: return "js";
    case 3: return "php";
    case 4: return "native";
    default: return "none";
  }
}

std::string b64(const uint8_t* p, size_t n) {
  static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = p[i] << 16 | (i + 1 < n ? p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
    o += t[v >> 18 & 63], o += t[v >> 12 & 63], o += i + 1 < n ? t[v >> 6 & 63] : '=', o += i + 2 < n ? t[v & 63] : '=';
  }
  return o;
}

bool starts_with(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }

// What leaves the observer of each write: only what made-by needs to name what was reached. An HTTP
// request keeps its method and path (not the query string, which can carry personal data) and its
// Host header; a response, its status line; every other header (Authorization, cookies) is dropped.
// SQL keeps its statement with each string literal blanked, at the same length (MySQL's packet
// length still cuts it where it ends). The Node preload's marker names only the caller.
std::string scrub(const uint8_t* p, size_t n) {
  std::string raw(reinterpret_cast<const char*>(p), n);
  static const char* methods[] = {"GET ", "POST ", "PUT ", "PATCH ", "DELETE ", "HEAD ", "OPTIONS "};
  bool request = false;
  for (const char* m : methods) request = request || starts_with(raw, m);
  if (request || starts_with(raw, "HTTP/1.")) {
    const auto eol = raw.find("\r\n");
    std::string line = raw.substr(0, eol);
    if (request) {
      const auto q = line.find('?');
      if (q != std::string::npos) {
        const auto sp = line.find(' ', q);
        line = line.substr(0, q) + (sp == std::string::npos ? "" : line.substr(sp));
      }
    }
    std::string out = line;
    if (eol != std::string::npos) {
      // The Host header, when it was captured whole.
      std::string low = raw;
      for (auto& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      const auto h = low.find("\r\nhost:");
      const auto end = h == std::string::npos ? std::string::npos : raw.find("\r\n", h + 2);
      out += "\r\n";
      if (end != std::string::npos) out += "Host:" + raw.substr(h + 7, end - h - 7) + "\r\n";
    }
    return out;
  }
  if (starts_with(raw, "OPTUM-MADEBY1 ")) return raw.substr(0, raw.find('\n') + 1);
  // SQL (Postgres 'Q'/'P', MySQL): string literals blanked, the length kept.
  bool in = false;
  for (size_t i = 5; i < raw.size(); ++i) {
    if (raw[i] == '\'') in = !in;
    else if (in) raw[i] = '?';
  }
  return raw;
}

std::string b64(const std::string& s) { return b64(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

nlohmann::json stack(const uint64_t* f, uint32_t n) {
  auto s = nlohmann::json::array();
  for (uint32_t i = 0; i < n && i < kFrames; ++i) s.push_back(f[i]);
  return s;
}

// Native programs (--native): their functions, by the file's device and inode (as /proc/<pid>/maps
// names a mapping).
struct NativeFn {
  uint64_t start, size;
  std::string name, file;
};
struct NativeBin {
  bool pie = false;
  std::vector<NativeFn> fns;  // by start
};
std::map<std::pair<uint64_t, uint64_t>, NativeBin> native_bins;  // (dev, ino) -> functions
struct Mapping {
  uint64_t start, end, offset, dev, ino;
};
std::map<uint32_t, std::vector<Mapping>> maps_of;
std::set<std::pair<uint32_t, uint64_t>> native_named;

std::vector<Mapping> read_maps(uint32_t pid) {
  std::vector<Mapping> out;
  std::ifstream f("/proc/" + std::to_string(pid) + "/maps");
  std::string line;
  while (std::getline(f, line)) {
    std::istringstream ss(line);
    std::string range, perms, off, dev;
    uint64_t ino = 0;
    ss >> range >> perms >> off >> dev >> ino;
    if (ino == 0 || perms.find('x') == std::string::npos) continue;
    const auto dash = range.find('-'), colon = dev.find(':');
    if (dash == std::string::npos || colon == std::string::npos) continue;
    out.push_back({std::stoull(range.substr(0, dash), nullptr, 16), std::stoull(range.substr(dash + 1), nullptr, 16),
                   std::stoull(off, nullptr, 16),
                   static_cast<uint64_t>(makedev(std::stoul(dev.substr(0, colon), nullptr, 16), std::stoul(dev.substr(colon + 1), nullptr, 16))), ino});
  }
  return out;
}

// Names each native frame of a process once: the function holding the return address (the byte
// before it: a call at a function's very end returns past it), in a --native program.
void name_native(uint32_t pid, const uint64_t* frames, uint32_t n) {
  bool reread = false;
  for (uint32_t i = 0; i < n && i < kFrames; ++i) {
    const uint64_t a = frames[i];
    if (!a || native_named.count({pid, a})) continue;
    const Mapping* m = nullptr;
    for (int pass = 0; pass < 2 && !m; ++pass) {
      if (pass == 1) {
        if (reread) break;
        maps_of[pid] = read_maps(pid), reread = true;
      }
      for (const auto& x : maps_of[pid])
        if (a >= x.start && a < x.end) m = &x;
    }
    if (!m) continue;
    const auto b = native_bins.find({m->dev, m->ino});
    if (b == native_bins.end()) continue;
    const uint64_t v = (b->second.pie ? a - m->start + m->offset : a) - 1;
    const auto& fns = b->second.fns;
    auto it = std::upper_bound(fns.begin(), fns.end(), v, [](uint64_t x, const NativeFn& f) { return x < f.start; });
    native_named.insert({pid, a});
    if (it == fns.begin()) continue;
    --it;
    if (v >= it->start + std::max<uint64_t>(it->size, 1)) continue;
    std::cout << nlohmann::json({{"kind", "made_by.name"}, {"lang", "native"}, {"pid", pid}, {"addr", a}, {"name", it->name}, {"file", it->file}})
                     .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace)
              << "\n";
  }
}

int on_event(void*, void* data, size_t size) {
  using nlohmann::json;
  const uint32_t kind = *static_cast<const uint32_t*>(data);
  if (kind == MB_WRITE && size >= sizeof(Write)) {
    const auto& e = *static_cast<const Write*>(data);
    ++writes;
    if (e.lang == 4) name_native(e.pid, e.frames, e.nframes);
    std::cout << json({{"kind", "made_by.write"}, {"lang", lang_name(e.lang)}, {"pid", e.pid}, {"tid", e.tid}, {"ns", e.ns}, {"fd", e.fd},
                       {"local", {e.la, e.lp}}, {"remote", {e.ra, e.rp}}, {"ctx", e.ctx}, {"build", e.build}, {"tls", e.tls == 1}, {"stack", stack(e.frames, e.nframes)},
                       {"bytes", b64(scrub(e.bytes, std::min<uint32_t>(e.nbytes, kBytes)))}})
                     .dump()
              << "\n";
  } else if (kind == MB_CONNECT && size >= sizeof(Connect)) {
    const auto& e = *static_cast<const Connect*>(data);
    ++connects;
    if (e.lang == 4) name_native(e.pid, e.frames, e.nframes);
    std::cout << json({{"kind", "made_by.connect"}, {"lang", lang_name(e.lang)}, {"pid", e.pid}, {"tid", e.tid}, {"ns", e.ns}, {"fd", e.fd},
                       {"remote", {e.addr, e.port}}, {"stack", stack(e.frames, e.nframes)}, {"handle", e.handle}})
                     .dump()
              << "\n";
  } else if (kind == MB_STACK && size >= sizeof(Stack)) {
    const auto& e = *static_cast<const Stack*>(data);
    ++stacks;
    if (e.lang == 4) name_native(e.pid, e.frames, e.nframes);
    static const char* at[] = {"", "handle", "url", "ref", "task", "go_request"};
    std::cout << json({{"kind", "made_by.stack"}, {"at", e.at < 6 ? at[e.at] : "?"}, {"lang", lang_name(e.lang)}, {"pid", e.pid},
                       {"tid", e.tid}, {"ns", e.ns}, {"key", e.key}, {"stack", stack(e.frames, e.nframes)}})
                     .dump()
              << "\n";
  } else if (kind == MB_TLS && size >= sizeof(Tls)) {
    const auto& e = *static_cast<const Tls*>(data);
    std::cout << json({{"kind", "made_by.tls"}, {"pid", e.pid}, {"ns", e.ns}, {"fd", e.fd}, {"local", {e.la, e.lp}},
                       {"remote", {e.ra, e.rp}}, {"failed", e.failed == 1}})
                     .dump()
              << "\n";
  } else if (kind == MB_NAME && size >= sizeof(Name)) {
    const auto& e = *static_cast<const Name*>(data);
    ++names;
    // Names are read from the program's memory: not necessarily UTF-8, so invalid bytes are replaced.
    std::cout << json({{"kind", "made_by.name"}, {"lang", lang_name(e.lang)}, {"pid", e.pid}, {"addr", e.addr},
                       {"name", std::string(e.name, strnlen(e.name, kNameLen))}, {"scope", std::string(e.scope, strnlen(e.scope, kNameLen))},
                       {"file", std::string(e.file, strnlen(e.file, kFileLen))}})
                     .dump(-1, ' ', false, json::error_handler_t::replace)
              << "\n";
  }
  return 0;
}

}  // namespace

nlohmann::json v8_offsets(const std::string& binary) {
  static const std::map<std::string, std::pair<std::string, int>> wanted = {
      {"v8dbg_off_fp_function", {"fp_function", 0}},
      {"v8dbg_off_fp_context_or_frame_type", {"fp_context", 0}},
      {"v8dbg_class_JSFunction__shared__SharedFunctionInfo", {"shared", 0}},
      {"v8dbg_class_SharedFunctionInfo__function_data__Object", {"function_data", 0}},
      {"v8dbg_HeapObjectTag", {"heap_object_tag", 0}},
      // V8 12.4 (Node 22) stopped publishing function_data (split in two in builds with V8's sandbox;
      // Node builds without it, where the field is the slot before name_or_scope_info).
      {"v8dbg_class_SharedFunctionInfo__name_or_scope_info__Tagged_Object_", {"function_data_fallback", -8}},
  };
  nlohmann::json out = nlohmann::json::object();
  elf_version(EV_CURRENT);
  const int fd = ::open(binary.c_str(), O_RDONLY);
  if (fd < 0) return out;
  Elf* elf = elf_begin(fd, ELF_C_READ, nullptr);
  std::map<std::string, uint64_t> addr;
  std::vector<GElf_Shdr> sections;
  for (Elf_Scn* scn = nullptr; elf && (scn = elf_nextscn(elf, scn));) {
    GElf_Shdr sh;
    if (!gelf_getshdr(scn, &sh)) continue;
    sections.push_back(sh);
    if (sh.sh_type != SHT_SYMTAB && sh.sh_type != SHT_DYNSYM) continue;
    Elf_Data* d = elf_getdata(scn, nullptr);
    for (size_t i = 0; d && i < sh.sh_size / sh.sh_entsize; ++i) {
      GElf_Sym sym;
      if (!gelf_getsym(d, static_cast<int>(i), &sym)) continue;
      const char* n = elf_strptr(elf, sh.sh_link, sym.st_name);
      if (n && wanted.count(n)) addr[n] = sym.st_value;
    }
  }
  for (const auto& [sym, a] : addr) {
    for (const auto& sh : sections) {
      if (sh.sh_type == SHT_NOBITS || a < sh.sh_addr || a >= sh.sh_addr + sh.sh_size) continue;
      int32_t v = 0;
      if (pread(fd, &v, sizeof v, static_cast<off_t>(sh.sh_offset + (a - sh.sh_addr))) == sizeof v)
        out[wanted.at(sym).first] = v + wanted.at(sym).second;
      break;
    }
  }
  if (elf) elf_end(elf);
  ::close(fd);
  if (!out.contains("function_data") && out.contains("function_data_fallback")) out["function_data"] = out["function_data_fallback"];
  out.erase("function_data_fallback");
  for (const char* k : {"fp_function", "fp_context", "shared", "function_data", "heap_object_tag"})
    if (!out.contains(k)) return nlohmann::json::object();
  return out;
}

bool made_by_start(const MadeByOptions& o, ring_buffer** rb) {
  skel = made_by_bpf__open();
  if (!skel) {
    std::cerr << "optum-observe: couldn't open the made-by programs\n";
    return false;
  }
  // CPython 3.12 (x86-64): PyThreadState.cframe, _PyCFrame.current_frame, _PyInterpreterFrame's
  // f_code, previous and owner, PyCodeObject's co_qualname and co_filename, a compact ASCII string's
  // data, PyThreadState.context.
  auto& c = skel->rodata->cfg;
  c.py_tstate_cframe = 56, c.py_cframe_current = 0, c.py_frame_code = 0, c.py_frame_prev = 8, c.py_frame_owner = 70;
  c.py_code_qualname = 128, c.py_code_filename = 112, c.py_unicode_data = 40, c.py_tstate_context = 208;
  c.py_call_soon_context = 72 + 16;  // localsplus[2]: call_soon(self, callback, *args, context=None)
  if (made_by_bpf__load(skel) != 0) {
    std::cerr << "optum-observe: couldn't load the made-by programs (" << strerror(errno) << ")\n";
    return false;
  }
  const uint8_t one = 1;
  for (const auto& name : o.comms) {
    char key[16] = {};
    strncpy(key, name.c_str(), sizeof key - 1);
    bpf_map__update_elem(skel->maps.mb_scope_comm, key, sizeof key, &one, sizeof one, BPF_ANY);
  }
  for (uint64_t id : o.cgroups) bpf_map__update_elem(skel->maps.mb_scope_cgroup, &id, sizeof id, &one, sizeof one, BPF_ANY);

  bpf_link* l = bpf_program__attach(skel->progs.mb_sys_enter);
  if (!l) {
    std::cerr << "optum-observe: couldn't attach the made-by syscall probe\n";
    return false;
  }
  links.push_back(l);
  for (const auto& py : o.python) {
    struct stat st {};
    if (::stat(py.c_str(), &st) != 0) {
      std::cerr << "optum-observe: made-by: no Python at " << py << "\n";
      continue;
    }
    LIBBPF_OPTS(bpf_uprobe_opts, uo, .func_name = "_PyEval_EvalFrameDefault");
    bpf_link* u = bpf_program__attach_uprobe_opts(skel->progs.py_eval, -1, py.c_str(), 0, &uo);
    if (!u) std::cerr << "optum-observe: made-by: couldn't probe Python's frame evaluation in " << py << "\n";
    else links.push_back(u), std::cerr << "optum-observe: made-by: Python frames from " << py << "\n";
  }
  // Node: each build's offsets (js_builds[i]) and its probes, cookie i.
  uint32_t build = 0;
  for (const auto& node : o.node) {
    const auto off = v8_offsets(node);
    if (off.empty()) {
      std::cerr << "optum-observe: made-by: no V8 metadata in " << node << " (an official Node build has it)\n";
      continue;
    }
    if (build >= JS_BUILDS) break;
    js_build jb{off["fp_function"].get<int>(), off["fp_context"].get<int>(), off["shared"].get<int>(), off["function_data"].get<int>(), off["heap_object_tag"].get<int>(), 0};
    bpf_map__update_elem(skel->maps.js_builds, &build, sizeof build, &jb, sizeof jb, BPF_ANY);
    struct P {
      bpf_program* prog;
      const char* func;
      bool needed;
    };
    const P probes[] = {
        {skel->progs.js_enter, "Builtins_CallApiCallbackGeneric", false},
        {skel->progs.js_enter, "Builtins_HandleApiCallOrConstruct", false},
        {skel->progs.js_enter, "Builtins_CEntry_Return1_ArgvOnStack_BuiltinExit", false},
        {skel->progs.js_enter, "Builtins_CEntry_Return1_ArgvOnStack_NoBuiltinExit", false},
        {skel->progs.js_handle_wrap,
         "_ZN4node10HandleWrapC2EPNS_11EnvironmentEN2v85LocalINS3_6ObjectEEEP11uv_handle_sNS_9AsyncWrap12ProviderTypeE", true},
        {skel->progs.js_tcp_connect, "uv_tcp_connect", true},
        {skel->progs.js_url_parse, "_ZN4node3url11BindingData5ParseERKN2v820FunctionCallbackInfoINS2_5ValueEEE", false},
        {skel->progs.js_uv_ref, "uv_ref", true},
    };
    int here = 0;
    for (const auto& p : probes) {
      LIBBPF_OPTS(bpf_uprobe_opts, uo, .bpf_cookie = build, .func_name = p.func);
      bpf_link* u = bpf_program__attach_uprobe_opts(p.prog, -1, node.c_str(), 0, &uo);
      if (u) links.push_back(u), ++here;
      else if (p.needed) std::cerr << "optum-observe: made-by: no " << p.func << " in " << node << "\n";
    }
    std::cerr << "optum-observe: made-by: Node frames from " << node << " (build " << build << ", " << here << " probes)\n";
    ++build;
  }
  // TLS: SSL_write and SSL_write_ex in each OpenSSL (the system's, a container's) and each Node binary
  // (OpenSSL built in).
  std::vector<std::string> ssl_files = o.libssl;
  ssl_files.insert(ssl_files.end(), o.node.begin(), o.node.end());
  for (const auto& lib : ssl_files) {
    struct stat st {};
    if (::stat(lib.c_str(), &st) != 0) continue;
    int here = 0;
    for (const char* fn : {"SSL_write", "SSL_write_ex"}) {
      LIBBPF_OPTS(bpf_uprobe_opts, uo, .func_name = fn);
      LIBBPF_OPTS(bpf_uprobe_opts, ur, .retprobe = true, .func_name = fn);
      bpf_link* a = bpf_program__attach_uprobe_opts(skel->progs.ssl_write, -1, lib.c_str(), 0, &uo);
      bpf_link* r = a ? bpf_program__attach_uprobe_opts(skel->progs.ssl_write_ret, -1, lib.c_str(), 0, &ur) : nullptr;
      if (a) links.push_back(a), ++here;
      if (r) links.push_back(r);
    }
    if (here) std::cerr << "optum-observe: made-by: TLS plaintext from " << lib << "\n";
  }
  // Native programs: their functions (symbols with sizes; the declaring file from debug information),
  // and Go's TLS where the program has it.
  for (const auto& path : o.native) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) {
      std::cerr << "optum-observe: made-by: no program at " << path << "\n";
      continue;
    }
    NativeBin nb;
    try {
      const auto f = optum::elf::read(path);
      nb.pie = f.type == 3;
      std::map<uint64_t, std::string> file_of;
      try {
        for (const auto& d : optum::dwarf::functions(f))
          if (d.has_code && d.is_main_range && !d.file.empty()) file_of.emplace(d.start, d.file);
      } catch (const optum::IrError& e) {
        std::cerr << "optum-observe: made-by: " << e.what() << " (named without source files)\n";
      }
      for (const auto& s : f.symtab)
        if (s.is_function() && s.defined() && s.value)
          nb.fns.push_back({s.value, s.size, s.name, file_of.count(s.value) ? file_of[s.value] : ""});
      std::sort(nb.fns.begin(), nb.fns.end(), [](const NativeFn& a, const NativeFn& b) { return a.start < b.start; });
      const auto& bin = native_bins[{static_cast<uint64_t>(st.st_dev), static_cast<uint64_t>(st.st_ino)}] = std::move(nb);
      std::cerr << "optum-observe: made-by: native frames from " << path << "\n";
      // Go: TLS plaintext, and net/http's client requests (each joined to its caller's stack).
      const std::pair<bpf_program*, const char*> go_probes[] = {
          {skel->progs.go_tls_write, "crypto/tls.(*Conn).Write"},
          {skel->progs.go_round_trip, "net/http.(*persistConn).roundTrip"},
          {skel->progs.go_request_write, "net/http.(*Request).write"},
      };
      for (const auto& [prog, fn] : go_probes) {
        if (!std::any_of(bin.fns.begin(), bin.fns.end(), [&](const NativeFn& x) { return x.name == fn; }))
          continue;
        LIBBPF_OPTS(bpf_uprobe_opts, uo, .func_name = fn);
        bpf_link* u = bpf_program__attach_uprobe_opts(prog, -1, path.c_str(), 0, &uo);
        if (u) links.push_back(u), std::cerr << "optum-observe: made-by: Go: " << fn << " in " << path << "\n";
        else std::cerr << "optum-observe: made-by: couldn't probe " << fn << " in " << path << "\n";
      }
    } catch (const optum::IrError& e) {
      std::cerr << "optum-observe: made-by: " << path << ": " << e.what() << "\n";
    }
  }
  // PHP: each build's offsets (php_builds[i]) and its request-startup probe, cookie i.
  uint32_t pb = 0;
  for (const auto& off : o.php) {
    if (pb >= PHP_BUILDS) break;
    try {
      php_build b{off.at("request_startup").get<unsigned long long>(), off.at("executor_globals").get<unsigned long long>(),
                  off.at("eg_current_execute_data").get<int>(), off.at("ed_func").get<int>(), off.at("ed_prev").get<int>(),
                  off.at("fn_type").get<int>(), off.at("user_function").get<int>(), off.at("fn_name").get<int>(),
                  off.at("fn_scope").get<int>(), off.at("ce_name").get<int>(), off.at("str_val").get<int>(),
                  off.at("fn_filename").get<int>()};
      bpf_map__update_elem(skel->maps.php_builds, &pb, sizeof pb, &b, sizeof b, BPF_ANY);
      const std::string lib = off.at("lib").get<std::string>();
      LIBBPF_OPTS(bpf_uprobe_opts, uo, .bpf_cookie = pb, .func_name = "php_request_startup");
      bpf_link* u = bpf_program__attach_uprobe_opts(skel->progs.php_request, -1, lib.c_str(), 0, &uo);
      if (!u) std::cerr << "optum-observe: made-by: couldn't probe php_request_startup in " << lib << "\n";
      else links.push_back(u), std::cerr << "optum-observe: made-by: PHP frames from " << lib << " (build " << pb << ")\n";
    } catch (const std::exception& ex) {
      std::cerr << "optum-observe: made-by: PHP offsets incomplete (" << ex.what() << ")\n";
    }
    ++pb;
  }
  const int fd = bpf_map__fd(skel->maps.mb_events);
  if (*rb) {
    if (ring_buffer__add(*rb, fd, on_event, nullptr) != 0) return false;
  } else if (!(*rb = ring_buffer__new(fd, on_event, nullptr, nullptr))) {
    return false;
  }
  return true;
}

nlohmann::json made_by_stats() {
  uint64_t v[4] = {};
  if (skel)
    for (uint32_t k = 0; k < 4; ++k) bpf_map__lookup_elem(skel->maps.mb_stats, &k, sizeof k, &v[k], sizeof v[k], 0);
  return {{"writes", writes}, {"connects", connects}, {"names", names}, {"stacks", stacks}, {"dropped_ring_full", v[0]}, {"stacks_walked", v[2]}};
}

void made_by_stop() {
  for (auto* l : links) bpf_link__destroy(l);
  links.clear();
  if (skel) made_by_bpf__destroy(skel);
  skel = nullptr;
}

}  // namespace optum_observe
