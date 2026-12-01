#pragma once
// What a process is, read from /proc without its cooperation (docs/plans/kernel-observer.md): the
// exact file it runs (a SHA-256, and the ELF build-id the compiler stamped), the script an interpreter
// runs and its hash, the package that installed the file (on the host: dpkg), and how it was started
// (its systemd unit or container, from its cgroup, and the processes above it: cron, a shell, a
// worker). Enough to say "crm_sync.py, hash X, run by cron in container Y", and to tie a process to
// its source in the code graph. Nothing personal: files, packages and units, never arguments.

#include <gelf.h>
#include <libelf.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum_observe {

inline std::string sha256_file(const std::string& path) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return "";
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
  std::vector<unsigned char> buf(1 << 20);
  size_t n;
  while ((n = std::fread(buf.data(), 1, buf.size(), f)) > 0) EVP_DigestUpdate(ctx, buf.data(), n);
  std::fclose(f);
  unsigned char md[EVP_MAX_MD_SIZE];
  unsigned int len = 0;
  EVP_DigestFinal_ex(ctx, md, &len);
  EVP_MD_CTX_free(ctx);
  static const char* hex = "0123456789abcdef";
  std::string out;
  for (unsigned i = 0; i < len; ++i) out += hex[md[i] >> 4], out += hex[md[i] & 15];
  return out;
}

// The GNU build-id note: the same id for every copy of one build, whatever its path.
inline std::string elf_build_id(const std::string& path) {
  if (elf_version(EV_CURRENT) == EV_NONE) return "";
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0) return "";
  std::string out;
  if (Elf* e = elf_begin(fd, ELF_C_READ, nullptr)) {
    Elf_Scn* scn = nullptr;
    while (out.empty() && (scn = elf_nextscn(e, scn)) != nullptr) {
      GElf_Shdr sh;
      if (!gelf_getshdr(scn, &sh) || sh.sh_type != SHT_NOTE) continue;
      Elf_Data* d = elf_getdata(scn, nullptr);
      size_t off = 0, name_off, desc_off;
      GElf_Nhdr nh;
      while (d && (off = gelf_getnote(d, off, &nh, &name_off, &desc_off)) > 0) {
        if (nh.n_type == NT_GNU_BUILD_ID && nh.n_namesz == 4 && std::memcmp(static_cast<char*>(d->d_buf) + name_off, "GNU", 4) == 0) {
          static const char* hex = "0123456789abcdef";
          const auto* p = static_cast<const unsigned char*>(d->d_buf) + desc_off;
          for (size_t i = 0; i < nh.n_descsz; ++i) out += hex[p[i] >> 4], out += hex[p[i] & 15];
          break;
        }
      }
    }
    elf_end(e);
  }
  ::close(fd);
  return out;
}

// Whether an ELF file's dynamic symbols define `name` (Node and Electron export OpenSSL's SSL_write
// from their own binary).
inline bool exports_symbol(const std::string& path, const char* name) {
  if (elf_version(EV_CURRENT) == EV_NONE) return false;
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0) return false;
  bool found = false;
  if (Elf* e = elf_begin(fd, ELF_C_READ, nullptr)) {
    Elf_Scn* scn = nullptr;
    while (!found && (scn = elf_nextscn(e, scn)) != nullptr) {
      GElf_Shdr sh;
      if (!gelf_getshdr(scn, &sh) || sh.sh_type != SHT_DYNSYM) continue;
      Elf_Data* d = elf_getdata(scn, nullptr);
      const size_t n = sh.sh_entsize ? sh.sh_size / sh.sh_entsize : 0;
      for (size_t i = 0; d && i < n && !found; ++i) {
        GElf_Sym sym;
        if (!gelf_getsym(d, static_cast<int>(i), &sym) || sym.st_shndx == SHN_UNDEF) continue;
        const char* nm = elf_strptr(e, sh.sh_link, sym.st_name);
        found = nm && std::strcmp(nm, name) == 0;
      }
    }
    elf_end(e);
  }
  ::close(fd);
  return found;
}

// The files in a process that hold OpenSSL's SSL_write: each libssl it has mapped, and its own
// executable when that exports it. As paths through the process's root, so a container's own copy is
// the one probed.
inline std::vector<std::string> tls_files_of(pid_t pid) {
  std::vector<std::string> out;
  const std::string proc = "/proc/" + std::to_string(pid);
  std::ifstream maps(proc + "/maps");
  std::set<std::string> seen;
  for (std::string line; std::getline(maps, line);) {
    const auto slash = line.find('/');
    if (slash == std::string::npos) continue;
    std::string path = line.substr(slash);
    if (path.ends_with(" (deleted)")) continue;
    const std::string base = path.substr(path.rfind('/') + 1);
    if (base.starts_with("libssl.so") && seen.insert(path).second) out.push_back(proc + "/root" + path);
  }
  char exe[1024];
  const ssize_t n = ::readlink((proc + "/exe").c_str(), exe, sizeof exe - 1);
  if (n > 0) {
    const std::string path = proc + "/root" + std::string(exe, static_cast<size_t>(n));
    if (exports_symbol(path, "SSL_write")) out.push_back(path);
  }
  return out;
}

// The host's installed files -> their package (dpkg's lists), read once, only when a host process needs it.
inline const std::map<std::string, std::string>& dpkg_owners() {
  static std::map<std::string, std::string> owners;
  static bool loaded = false;
  if (loaded) return owners;
  loaded = true;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator("/var/lib/dpkg/info", ec)) {
    const std::string name = entry.path().filename().string();
    if (!name.ends_with(".list")) continue;
    std::string pkg = name.substr(0, name.size() - 5);
    pkg = pkg.substr(0, pkg.find(':'));
    std::ifstream in(entry.path());
    for (std::string line; std::getline(in, line);) owners.emplace(line, pkg);
  }
  return owners;
}

inline std::string package_of(const std::string& path) {
  const auto& o = dpkg_owners();
  for (const std::string& p : {path, path.starts_with("/usr/") ? path.substr(4) : "/usr" + path}) {  // merged /usr: /bin is /usr/bin
    if (auto it = o.find(p); it != o.end()) return it->second;
  }
  return "";
}

inline std::string read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct Stat {
  pid_t ppid = 0;
  std::string comm;
};
inline Stat stat_of(pid_t pid) {
  const std::string s = read_file("/proc/" + std::to_string(pid) + "/stat");
  Stat out;
  const auto open = s.find('('), close = s.rfind(')');
  if (open == std::string::npos || close == std::string::npos) return out;
  out.comm = s.substr(open + 1, close - open - 1);
  int ppid = 0;
  std::sscanf(s.c_str() + close + 2, "%*c %d", &ppid);
  out.ppid = ppid;
  return out;
}

// The unit or container a process runs in, from its cgroup path.
inline nlohmann::json started_in(pid_t pid) {
  nlohmann::json out = nlohmann::json::object();
  std::string cg = read_file("/proc/" + std::to_string(pid) + "/cgroup");
  const auto nl = cg.find('\n');
  cg = cg.substr(0, nl);
  const auto colon = cg.rfind(':');
  const std::string path = colon == std::string::npos ? cg : cg.substr(colon + 1);
  out["cgroup"] = path;
  std::string seg;
  for (size_t i = 0; i <= path.size(); ++i) {
    if (i < path.size() && path[i] != '/') {
      seg += path[i];
      continue;
    }
    if (seg.starts_with("docker-") && seg.ends_with(".scope")) out["container_id"] = seg.substr(7, 12);
    else if (seg.ends_with(".service")) out["unit"] = seg;
    seg.clear();
  }
  return out;
}

// Whether a process sees the host's filesystem (not a container's).
inline bool on_host(pid_t pid) {
  struct stat a {}, b {};
  return ::stat(("/proc/" + std::to_string(pid) + "/root/").c_str(), &a) == 0 && ::stat("/", &b) == 0 && a.st_ino == b.st_ino &&
         a.st_dev == b.st_dev;
}

// The identity of a process: `program` is the script it runs (as program_of finds it), or empty.
inline nlohmann::json identity_of(pid_t pid, const std::string& program) {
  static std::map<std::pair<dev_t, ino_t>, nlohmann::json> by_file;  // a file hashed once, however many processes run it
  nlohmann::json id = nlohmann::json::object();
  const std::string proc = "/proc/" + std::to_string(pid);
  if (::access(proc.c_str(), F_OK) != 0) return {{"gone", "the process ended before it could be identified"}};
  struct stat st {};
  if (::stat((proc + "/exe").c_str(), &st) == 0) {
    auto [it, fresh] = by_file.try_emplace({st.st_dev, st.st_ino});
    if (fresh) {
      it->second["exe_sha256"] = sha256_file(proc + "/exe");
      if (const std::string b = elf_build_id(proc + "/exe"); !b.empty()) it->second["exe_build_id"] = b;
    }
    id.update(it->second);
  }
  const bool host = on_host(pid);
  id["on_host"] = host;
  if (host) {
    char exe[1024];
    const ssize_t n = ::readlink((proc + "/exe").c_str(), exe, sizeof exe - 1);
    if (n > 0)
      if (const std::string pkg = package_of(std::string(exe, static_cast<size_t>(n))); !pkg.empty()) id["package"] = pkg;
  }
  if (!program.empty() && !program.starts_with("-m ")) {
    std::string file = program;
    if (file[0] != '/') {
      char cwd[1024];
      const ssize_t n = ::readlink((proc + "/cwd").c_str(), cwd, sizeof cwd - 1);
      if (n > 0) file = std::string(cwd, static_cast<size_t>(n)) + "/" + file;
    }
    if (const std::string h = sha256_file(proc + "/root" + file); !h.empty()) id["program_sha256"] = h;
  }
  id.update(started_in(pid));
  // The processes above it, nearest first, to the first that isn't a shell or a wrapper.
  nlohmann::json chain = nlohmann::json::array();
  pid_t p = stat_of(pid).ppid;
  for (int i = 0; i < 6 && p > 1; ++i) {
    const Stat s = stat_of(p);
    if (s.comm.empty()) break;
    chain.push_back(s.comm);
    p = s.ppid;
  }
  id["started_by"] = chain;
  return id;
}

}  // namespace optum_observe
