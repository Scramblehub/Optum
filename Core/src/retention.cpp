#include "optum/retention.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>

#include "optum/audit.hpp"
#include "optum/ir.hpp"

namespace optum {
namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

double days_from_civil(int y, int m, int d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const int yoe = y - era * 400;
  const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return static_cast<double>(era) * 146097 + doe - 719468;
}

std::string iso_utc(double secs) {
  const auto t = static_cast<std::time_t>(secs);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

// A recording file held under flock(LOCK_EX): the writers (testco/observe/recording_lock.py) take the
// same lock for each line and reopen the path if it was swapped meanwhile, so nothing is appended between
// retention reading a file and replacing it. Read through the held descriptor.
struct LockedFile {
  int fd = -1;
  ~LockedFile() {
    if (fd >= 0) ::close(fd);
  }
};

std::string read_locked(const fs::path& p, LockedFile& lf) {
  lf.fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
  if (lf.fd < 0) throw IrError("cannot read " + p.string() + ": " + std::strerror(errno));
  while (::flock(lf.fd, LOCK_EX) != 0)
    if (errno != EINTR) throw IrError("cannot lock " + p.string() + ": " + std::strerror(errno));
  std::string text;
  char buf[65536];
  for (;;) {
    const ssize_t n = ::read(lf.fd, buf, sizeof buf);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) throw IrError("cannot read " + p.string() + ": " + std::strerror(errno));
    if (n == 0) break;
    text.append(buf, static_cast<std::size_t>(n));
  }
  return text;
}

std::string read_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) throw IrError("cannot read " + p.string());
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::vector<std::string> split_lines(const std::string& text) {
  std::vector<std::string> out;
  std::size_t pos = 0;
  while (pos < text.size()) {
    auto nl = text.find('\n', pos);
    if (nl == std::string::npos) nl = text.size();
    out.push_back(text.substr(pos, nl - pos));
    pos = nl + 1;
  }
  return out;
}

// Writes `data` to a new file beside `target`, fsynced, and returns its path. The name is unique and the
// file created exclusively, never through a link: a name planted in advance (a symlink to another file)
// is refused, not followed and truncated.
fs::path write_synced(const fs::path& target, const std::string& data) {
  std::random_device rd;
  int fd = -1;
  fs::path path;
  for (int attempt = 0; attempt < 16 && fd < 0; ++attempt) {
    char suffix[24];
    std::snprintf(suffix, sizeof suffix, "%08x%08x", rd(), rd());
    path = target.parent_path() / ("." + target.filename().string() + ".optum-tmp-" + suffix);
    fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0 && errno != EEXIST) throw IrError("cannot write " + path.string() + ": " + std::strerror(errno));
  }
  if (fd < 0) throw IrError("cannot create a staging file beside " + target.string());
  struct stat st{};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1) {
    ::close(fd);
    throw IrError(path.string() + ": the staging file isn't a new plain file");
  }
  std::size_t off = 0;
  while (off < data.size()) {
    const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) {
      const int e = errno;
      ::close(fd);
      throw IrError("error writing " + path.string() + ": " + std::strerror(e));
    }
    off += static_cast<std::size_t>(n);
  }
  if (::fsync(fd) != 0) {
    const int e = errno;
    ::close(fd);
    throw IrError("fsync failed on " + path.string() + ": " + std::strerror(e));
  }
  if (::close(fd) != 0) throw IrError("closing " + path.string() + " failed: " + std::strerror(errno));
  return path;
}

void sync_dir(const fs::path& dir) {
  const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY);
  if (fd >= 0) {
    ::fsync(fd);
    ::close(fd);
  }
}

// SHA-256 over the sorted line hashes (one per line) and the count.
std::string root_hash(std::vector<std::string> hashes) {
  std::sort(hashes.begin(), hashes.end());
  std::string s;
  for (const auto& h : hashes) s += h + "\n";
  return sha256_hex(s + std::to_string(hashes.size()));
}

bool icontains(const std::string& hay, const std::string& needle) {
  auto lower = [](std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
  };
  return lower(hay).find(lower(needle)) != std::string::npos;
}

std::vector<fs::path> recording_files(const fs::path& dir) {
  if (!fs::is_directory(dir)) throw IrError(dir.string() + ": not a folder of recordings");
  std::vector<fs::path> files;
  for (const auto& e : fs::directory_iterator(dir))
    if (e.is_regular_file() && e.path().extension() == ".jsonl") files.push_back(e.path());
  std::sort(files.begin(), files.end());
  return files;
}

}  // namespace

std::optional<double> parse_iso_time(const std::string& t) {
  int y = 0, mo = 0, d = 0, h = 0, mi = 0;
  double s = 0;
  int consumed = 0;
  if (t.size() < 10 || std::sscanf(t.c_str(), "%4d-%2d-%2d%n", &y, &mo, &d, &consumed) != 3 || consumed != 10) return std::nullopt;
  if (mo < 1 || mo > 12 || d < 1) return std::nullopt;
  static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
  if (d > days[mo - 1] + (mo == 2 && leap ? 1 : 0)) return std::nullopt;  // no 2026-02-31
  const std::string rest = t.substr(static_cast<std::size_t>(consumed));
  double tz = 0;
  if (!rest.empty()) {
    if (rest[0] != 'T' && rest[0] != ' ') return std::nullopt;
    int n = 0;
    if (std::sscanf(rest.c_str() + 1, "%2d:%2d:%lf%n", &h, &mi, &s, &n) != 3) return std::nullopt;
    if (h < 0 || h > 23 || mi < 0 || mi > 59 || !(s >= 0 && s < 61)) return std::nullopt;
    const std::string z = rest.substr(static_cast<std::size_t>(n) + 1);
    if (!z.empty() && z != "Z") {
      int th = 0, tm = 0, used = 0;
      if ((z[0] != '+' && z[0] != '-') || std::sscanf(z.c_str() + 1, "%2d:%2d%n", &th, &tm, &used) != 2) return std::nullopt;
      if (static_cast<std::size_t>(used) + 1 != z.size() || th < 0 || th > 14 || tm < 0 || tm > 59) return std::nullopt;  // nothing after it
      tz = (z[0] == '-' ? -1.0 : 1.0) * (th * 3600.0 + tm * 60.0);
    }
  }
  return days_from_civil(y, mo, d) * 86400.0 + h * 3600.0 + mi * 60.0 + s - tz;
}

json recordings_apply(const fs::path& dir, const fs::path& audit_log, const std::string& action,
                      const RetentionSelector& sel, bool dry_run, const std::string& actor, double now) {
  const AuditCheck chk = audit_verify(audit_log);
  if (!chk.ok) throw IrError(audit_log.string() + ": the audit log is broken (" + chk.problem + "); refusing to run");
  if (now == 0)
    now = static_cast<double>(
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  if (!sel.all && !sel.keep_days && !sel.tool && !sel.before && !sel.client)
    throw IrError("nothing selected: give --keep-days, --tool, --before, --client or --all");
  std::optional<double> cutoff;
  if (sel.keep_days) {
    if (!(*sel.keep_days >= 0)) throw IrError("--keep-days must be 0 or more");
    cutoff = now - *sel.keep_days * 86400.0;
  }
  if (sel.before) {
    const auto b = parse_iso_time(*sel.before);
    if (!b) throw IrError("--before: '" + *sel.before + "' is not an ISO time (e.g. 2026-11-01 or 2026-11-01T12:00:00Z)");
    cutoff = cutoff ? std::min(*cutoff, *b) : *b;
  }

  struct Plan {
    fs::path path;
    std::vector<std::string> kept;
    std::string before_text, after_text;
    std::size_t total = 0, untimed = 0;
    std::vector<std::string> removed_hashes;
  };
  std::vector<Plan> plans;
  std::map<fs::path, LockedFile> locks;  // held until the replacements are in place
  for (const auto& path : recording_files(dir)) {
    Plan p;
    p.path = path;
    p.before_text = read_locked(path, locks[path]);
    const std::string stem = path.stem().string();
    for (const auto& line : split_lines(p.before_text)) {
      if (line.empty()) continue;
      ++p.total;
      const json rec = json::parse(line, nullptr, false);
      const bool is_obj = rec.is_object();
      std::optional<double> started;
      if (is_obj && rec.contains("started") && rec["started"].is_string())
        started = parse_iso_time(rec["started"].get<std::string>());
      bool remove = true;
      if (sel.tool) {
        const bool match = stem == *sel.tool || (is_obj && rec.contains("tool") && rec["tool"].is_string() &&
                                                 rec["tool"].get<std::string>() == *sel.tool);
        remove = remove && match;
      }
      if (sel.client) {
        bool match = false;
        if (is_obj) {
          if (rec.contains("client") && rec["client"].is_string())
            match = icontains(rec["client"].get<std::string>(), *sel.client);
          if (!match && rec.contains("request") && rec["request"].is_object() && rec["request"].contains("headers") &&
              rec["request"]["headers"].is_object())
            for (const auto& [k, v] : rec["request"]["headers"].items())
              if (v.is_string() && icontains(k, "user-agent") && icontains(v.get<std::string>(), *sel.client))
                match = true;
        }
        remove = remove && match;
      }
      if (cutoff) {
        if (!started) {
          ++p.untimed;  // can't tell how old it is: kept, and counted
          remove = false;
        } else {
          remove = remove && *started < *cutoff;
        }
      }
      if (remove) p.removed_hashes.push_back(sha256_hex(line));
      else p.kept.push_back(line);
    }
    for (const auto& k : p.kept) p.after_text += k + "\n";
    if (p.removed_hashes.empty()) p.after_text = p.before_text;  // untouched file: not rewritten
    plans.push_back(std::move(p));
  }

  json files = json::array();
  std::size_t total_removed = 0, total_untimed = 0;
  for (const auto& p : plans) {
    auto sorted = p.removed_hashes;
    std::sort(sorted.begin(), sorted.end());
    total_removed += p.removed_hashes.size();
    total_untimed += p.untimed;
    files.push_back({{"file", p.path.filename().string()},
                     {"records", p.total},
                     {"removed", p.removed_hashes.size()},
                     {"kept", p.kept.size()},
                     {"kept_untimed", p.untimed},
                     {"removed_line_sha256", sorted},
                     {"removed_root_sha256", root_hash(sorted)},
                     {"file_sha256_before", sha256_hex(p.before_text)},
                     {"file_sha256_after", sha256_hex(p.after_text)}});
  }
  json selector = {{"all", sel.all}};
  if (sel.keep_days) selector["keep_days"] = *sel.keep_days;
  if (sel.tool) selector["tool"] = *sel.tool;
  if (sel.before) selector["before"] = *sel.before;
  if (sel.client) selector["client"] = *sel.client;
  json detail = {{"selector", selector},
                 {"run_at", iso_utc(now)},
                 {"files", files},
                 {"total_removed", total_removed},
                 {"total_kept_untimed", total_untimed}};
  if (dry_run) {
    detail["dry_run"] = true;
    return detail;
  }

  // Stage every new file first, so a failure leaves the recordings and the log untouched; then
  // record the proof; then swap the files in.
  std::vector<std::pair<fs::path, fs::path>> swaps;
  auto cleanup = [&] {
    for (const auto& s : swaps) {
      std::error_code ec;
      fs::remove(s.first, ec);
    }
  };
  json entry;
  try {
    for (const auto& p : plans) {
      if (p.removed_hashes.empty()) continue;
      swaps.emplace_back(write_synced(p.path, p.after_text), p.path);
    }
    // Before the proof is written: each file is still the one read, at the size read. A writer that
    // doesn't take the lock and appended anyway stops it here, with nothing recorded or replaced.
    for (const auto& p : plans) {
      if (p.removed_hashes.empty()) continue;
      struct stat held{}, current{};
      if (::fstat(locks[p.path].fd, &held) != 0 || ::stat(p.path.c_str(), &current) != 0 || held.st_ino != current.st_ino ||
          held.st_dev != current.st_dev || static_cast<std::size_t>(held.st_size) != p.before_text.size())
        throw IrError(p.path.string() + ": changed while retention ran (a write without the lock): nothing deleted; run it again");
    }
    entry = audit_append(audit_log, actor, action, dir.string(), detail);
  } catch (...) {
    cleanup();
    throw;
  }
  for (const auto& s : swaps) fs::rename(s.first, s.second);
  if (!swaps.empty()) sync_dir(dir);
  detail["audit_entry"] = {{"seq", entry["seq"]}, {"hash", entry["hash"]}};
  return detail;
}

DeletionCheck recordings_verify_deleted(const fs::path& dir, const fs::path& audit_log) {
  const AuditCheck chk = audit_verify(audit_log);
  if (!chk.ok) throw IrError(audit_log.string() + ": the audit log is broken (" + chk.problem + "); refusing to verify");
  std::set<std::string> present;
  for (const auto& path : recording_files(dir))
    for (const auto& line : split_lines(read_file(path)))
      if (!line.empty()) present.insert(sha256_hex(line));
  DeletionCheck r;
  std::ifstream in(audit_log);
  for (std::string line; std::getline(in, line);) {
    const json e = json::parse(line, nullptr, false);
    if (!e.is_object() || !e.value("action", std::string()).starts_with("recordings.")) continue;
    ++r.entries;
    const std::string where = "audit entry " + std::to_string(e.value("seq", 0));
    if (!e.contains("detail") || !e["detail"].contains("files")) continue;
    for (const auto& f : e["detail"]["files"]) {
      const std::string name = f.value("file", std::string("?"));
      const auto hashes = f.value("removed_line_sha256", std::vector<std::string>{});
      if (f.value("removed", std::size_t{0}) != hashes.size() ||
          root_hash(hashes) != f.value("removed_root_sha256", std::string()))
        r.problems.push_back(where + ", " + name + ": the hash list doesn't match its count or root");
      for (const auto& h : hashes) {
        ++r.hashes_checked;
        if (present.count(h))
          r.problems.push_back(where + ", " + name + ": a removed line (sha256 " + h + ") is present again");
      }
    }
  }
  r.ok = r.problems.empty();
  return r;
}

}  // namespace optum
