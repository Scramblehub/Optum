#include "optum/audit.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <set>

#include "optum/ir.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace optum {
namespace {

using json = nlohmann::json;

// ------------------------------------------------------------------------------- SHA-256 (FIPS 180-4)

constexpr std::array<std::uint32_t, 64> K = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

}  // namespace

std::string sha256_hex(std::string_view data) {
  std::array<std::uint32_t, 8> h = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  std::string msg(data);
  const std::uint64_t bits = static_cast<std::uint64_t>(msg.size()) * 8;
  msg.push_back(static_cast<char>(0x80));
  while (msg.size() % 64 != 56) msg.push_back('\0');
  for (int i = 7; i >= 0; --i) msg.push_back(static_cast<char>((bits >> (i * 8)) & 0xff));
  for (std::size_t chunk = 0; chunk < msg.size(); chunk += 64) {
    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i) {
      const auto b = [&](std::size_t k) { return static_cast<std::uint32_t>(static_cast<unsigned char>(msg[chunk + 4 * i + k])); };
      w[i] = (b(0) << 24) | (b(1) << 16) | (b(2) << 8) | b(3);
    }
    for (std::size_t i = 16; i < 64; ++i) {
      const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (std::size_t i = 0; i < 64; ++i) {
      const std::uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
      const std::uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
      hh = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }
  std::string out;
  char buf[9];
  for (const auto v : h) {
    std::snprintf(buf, sizeof buf, "%08x", v);
    out += buf;
  }
  return out;
}

namespace {

std::string now_utc() {
  const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

// Seconds since the epoch for "YYYY-MM-DDTHH:MM:SSZ"; -1 if it isn't one.
double epoch(const std::string& t) {
  int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
  if (std::sscanf(t.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6) return -1;
  y -= mo <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const int yoe = y - era * 400;
  const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (static_cast<double>(era) * 146097 + doe - 719468) * 86400.0 + h * 3600.0 + mi * 60.0 + s;
}

std::string iso(double secs) {
  const auto t = static_cast<std::time_t>(secs);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

// The hash of an entry: its previous hash and every other field, keys sorted (json's default).
std::string entry_hash(const json& e) {
  json body = e;
  body.erase("hash");
  return sha256_hex(e.value("prev", "") + body.dump());
}

std::vector<json> read_log(const std::filesystem::path& log) {
  std::vector<json> out;
  std::ifstream in(log);
  std::string line;
  std::size_t n = 0;
  while (std::getline(in, line)) {
    ++n;
    if (line.empty()) continue;
    try {
      out.push_back(json::parse(line));
    } catch (const json::exception&) {
      out.push_back(json{{"__unreadable", n}});
    }
  }
  return out;
}

}  // namespace

AuditCheck audit_verify(const std::filesystem::path& log) {
  AuditCheck c;
  std::string prev;
  std::size_t line = 0;
  for (const auto& e : read_log(log)) {
    ++line;
    if (e.contains("__unreadable")) {
      c.ok = false;
      c.problem = "line " + std::to_string(line) + ": not a JSON entry";
      return c;
    }
    if (e.value("prev", "") != prev) {
      c.ok = false;
      c.problem = "line " + std::to_string(line) + ": doesn't follow the line before (a line removed, added or moved)";
      return c;
    }
    if (e.value("seq", 0) != static_cast<long long>(line)) {
      c.ok = false;
      c.problem = "line " + std::to_string(line) + ": sequence number " + std::to_string(e.value("seq", 0));
      return c;
    }
    if (entry_hash(e) != e.value("hash", "")) {
      c.ok = false;
      c.problem = "line " + std::to_string(line) + ": hash doesn't match its content (edited)";
      return c;
    }
    prev = e["hash"].get<std::string>();
    ++c.entries;
  }
  c.head = prev;
  return c;
}

json audit_append(const std::filesystem::path& log, const std::string& actor, const std::string& action,
                  const std::string& subject, const json& detail, const std::string& at) {
  if (log.has_parent_path()) std::filesystem::create_directories(log.parent_path());
  // One writer at a time: the log is locked from verifying its head to the new entry being on disk, so two
  // processes can't both append after the same head and fork the chain.
  const int fd = ::open(log.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
  if (fd < 0) throw IrError(log.string() + ": cannot open for writing (" + std::strerror(errno) + ")");
  struct Closer {
    int fd;
    ~Closer() {
      if (fd >= 0) ::close(fd);  // the lock goes with it
    }
  } closer{fd};
  while (::flock(fd, LOCK_EX) != 0)
    if (errno != EINTR) throw IrError(log.string() + ": cannot lock (" + std::strerror(errno) + ")");
  const AuditCheck c = audit_verify(log);
  if (!c.ok) throw IrError(log.string() + ": the audit log is broken (" + c.problem + "); not appending to it");
  json e = {{"seq", static_cast<long long>(c.entries + 1)},
            {"at", at.empty() ? now_utc() : at},
            {"actor", actor},
            {"action", action},
            {"subject", subject},
            {"detail", detail},
            {"prev", c.head}};
  e["hash"] = entry_hash(e);
  // The whole line, then fsync: success is returned only once the entry is durable. A failure part-way
  // (a full disk, a quota) is undone back to the old length, so the chain stays verifiable, and thrown.
  struct stat st{};
  if (::fstat(fd, &st) != 0) throw IrError(log.string() + ": cannot read its size (" + std::strerror(errno) + ")");
  const off_t before = st.st_size;
  const std::string text = e.dump() + "\n";
  std::size_t done = 0;
  std::string failed;
  while (done < text.size()) {
    const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) {
      failed = n < 0 ? std::strerror(errno) : "nothing written";
      break;
    }
    done += static_cast<std::size_t>(n);
  }
  if (failed.empty() && ::fsync(fd) != 0) failed = std::string("fsync: ") + std::strerror(errno);
  if (!failed.empty()) {
    if (::ftruncate(fd, before) != 0)
      throw IrError(log.string() + ": the entry couldn't be written (" + failed + "), and cutting the partial line failed too: verify the log");
    throw IrError(log.string() + ": the entry couldn't be written (" + failed + "); nothing was appended");
  }
  const int fdc = closer.fd;
  closer.fd = -1;
  if (::close(fdc) != 0) throw IrError(log.string() + ": closing after the write failed (" + std::strerror(errno) + ")");
  return e;
}

json audit_approve(const std::filesystem::path& log, const std::string& stage, const std::string& step,
                   const std::vector<std::string>& approvers, const json& checks, double valid_hours,
                   const std::string& at) {
  std::set<std::string> names;
  for (const auto& a : approvers) {
    if (!a.empty()) names.insert(a);
  }
  if (names.empty()) throw IrError("an approval needs at least one named approver");
  const std::string when = at.empty() ? now_utc() : at;
  json detail = {{"stage", stage},
                 {"step", step},
                 {"approvers", std::vector<std::string>(names.begin(), names.end())},
                 {"checks", checks},
                 {"expires_at", iso(epoch(when) + valid_hours * 3600.0)}};
  return audit_append(log, *names.begin(), "approve", stage + "/" + step, detail, when);
}

void audit_init_test_bench(const std::filesystem::path& log) {
  if (std::filesystem::exists(log) && std::filesystem::file_size(log) > 0) {
    throw IrError(log.string() + ": a test-bench log must be new and empty (an existing log is never turned into one)");
  }
  audit_append(log, "optum audit init-test-bench", "test_bench_log", "test bench",
               {{"note", "a test-bench log: approvals in it may come from the test bench's automated approver, not "
                         "people. For the test company only; never for a real company."}});
}

bool audit_is_test_bench(const std::filesystem::path& log) {
  const auto entries = read_log(log);
  return !entries.empty() && entries.front().value("action", "") == "test_bench_log" && audit_verify(log).ok;
}

json audit_approve_test(const std::filesystem::path& log, const std::string& stage, const std::string& step,
                        const std::string& reason, double valid_hours) {
  if (!audit_is_test_bench(log)) {
    throw IrError(log.string() + ": not a test-bench log; the test bench's approver can't approve anything here");
  }
  const std::string when = now_utc();
  json detail = {{"stage", stage},
                 {"step", step},
                 {"approvers", {"test bench approver 1", "test bench approver 2"}},
                 {"test_bench", true},
                 {"reason", reason},
                 {"checks", json::object()},
                 {"expires_at", iso(epoch(when) + valid_hours * 3600.0)}};
  return audit_append(log, "test bench approver", "approve", stage + "/" + step, detail, when);
}

ApprovalResult audit_use_approval(const std::filesystem::path& log, const std::string& stage, const std::string& step,
                                  std::size_t min_approvers, const std::string& actor, const std::string& at,
                                  bool accept_test_bench) {
  const bool test_log = audit_is_test_bench(log);
  ApprovalResult r;
  const AuditCheck c = audit_verify(log);
  if (!c.ok) {
    r.reason = "the audit log is broken (" + c.problem + ")";
    return r;
  }
  const std::string when = at.empty() ? now_utc() : at;
  const std::string subject = stage + "/" + step;
  const auto entries = read_log(log);
  std::set<std::string> used;
  for (const auto& e : entries) {
    if (e.value("action", "") == "step_run" && e.contains("detail")) used.insert(e["detail"].value("approval", ""));
  }
  std::string why = "no approval for " + subject;
  bool explained = false;  // the reason given is the latest approval's: the one people would expect to apply
  auto because = [&](std::string w) {
    if (!explained) why = std::move(w);
    explained = true;
  };
  for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
    const json& e = *it;
    if (e.value("action", "") != "approve" || e.value("subject", "") != subject) continue;
    const std::string h = e.value("hash", "");
    const json& d = e["detail"];
    if (d.value("test_bench", false) && !(accept_test_bench && test_log)) {
      because("the approval for " + subject + " is the test bench's, not people's; it counts only on a test-bench log, "
              "when the test bench is asked for");
      continue;
    }
    if (used.count(h)) {
      because("the approval for " + subject + " has already been used; a new run needs a new approval");
      continue;
    }
    if (epoch(d.value("expires_at", "")) < epoch(when)) {
      because("the approval for " + subject + " expired at " + d.value("expires_at", ""));
      continue;
    }
    if (d["approvers"].size() < min_approvers) {
      because(subject + " needs " + std::to_string(min_approvers) + " different approvers; the approval has " +
              std::to_string(d["approvers"].size()));
      continue;
    }
    audit_append(log, actor, "step_run", subject, {{"approval", h}, {"approvers", d["approvers"]}}, when);
    r.granted = true;
    r.approval = h;
    r.reason = "approved by " + d["approvers"].dump() + " at " + e.value("at", "");
    return r;
  }
  r.reason = why;
  return r;
}

}  // namespace optum
