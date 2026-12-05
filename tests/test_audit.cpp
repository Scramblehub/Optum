#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "optum/audit.hpp"

using namespace optum;
namespace fs = std::filesystem;

namespace {
fs::path fresh(const char* name) {
  const fs::path p = fs::temp_directory_path() / (std::string("optum_audit_") + name + ".jsonl");
  fs::remove(p);
  return p;
}
std::vector<std::string> lines(const fs::path& p) {
  std::ifstream in(p);
  std::vector<std::string> out;
  for (std::string l; std::getline(in, l);) out.push_back(l);
  return out;
}
void write(const fs::path& p, const std::vector<std::string>& ls) {
  std::ofstream out(p, std::ios::trunc);
  for (const auto& l : ls) out << l << "\n";
}
}  // namespace

TEST_CASE("audit: SHA-256 matches the standard's test vectors", "[audit]") {
  CHECK(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  CHECK(sha256_hex(std::string(1000, 'a')).size() == 64);
}

TEST_CASE("audit: a chain that shows edits, removals and reordering", "[audit]") {
  const auto log = fresh("chain");
  for (int i = 0; i < 4; ++i) audit_append(log, "harness", "step", "stage1/shadow", {{"i", i}}, "2026-11-21T10:00:00Z");
  auto ok = audit_verify(log);
  REQUIRE(ok.ok);
  CHECK(ok.entries == 4);
  const auto good = lines(log);

  auto edited = good;
  edited[1].replace(edited[1].find("\"i\":1"), 5, "\"i\":9");
  write(log, edited);
  CHECK_FALSE(audit_verify(log).ok);
  CHECK(audit_verify(log).problem.starts_with("line 2"));
  CHECK_THROWS(audit_append(log, "x", "y", "z", nlohmann::json::object()));  // won't write to a broken log

  write(log, {good[0], good[2], good[3]});  // a line removed
  CHECK(audit_verify(log).problem.starts_with("line 2"));
  write(log, {good[0], good[2], good[1], good[3]});  // reordered
  CHECK_FALSE(audit_verify(log).ok);
  write(log, good);
  CHECK(audit_verify(log).head == ok.head);
}

TEST_CASE("audit: approvals are per step, by distinct people, unexpired, and used once", "[audit]") {
  const auto log = fresh("approvals");
  const char* t0 = "2026-11-21T10:00:00Z";
  CHECK_FALSE(audit_use_approval(log, "stage1", "switch", 2, "harness", t0).granted);  // none yet

  audit_approve(log, "stage1", "switch", {"Ana", "Ana"}, {{"orders", "ok"}}, 24, t0);  // one person, twice
  auto r = audit_use_approval(log, "stage1", "switch", 2, "harness", t0);
  CHECK_FALSE(r.granted);
  CHECK(r.reason.find("2 different approvers") != std::string::npos);

  audit_approve(log, "stage1", "retire", {"Ana", "Ben"}, {}, 24, t0);  // another step doesn't count
  CHECK_FALSE(audit_use_approval(log, "stage1", "switch", 2, "harness", t0).granted);

  audit_approve(log, "stage1", "switch", {"Ana", "Ben"}, {{"orders", "ok"}}, 1, t0);
  CHECK_FALSE(audit_use_approval(log, "stage1", "switch", 2, "harness", "2026-11-21T12:00:00Z").granted);  // expired

  audit_approve(log, "stage1", "switch", {"Ana", "Ben"}, {{"orders", "ok"}}, 24, t0);
  r = audit_use_approval(log, "stage1", "switch", 2, "harness", "2026-11-21T11:00:00Z");
  CHECK(r.granted);
  r = audit_use_approval(log, "stage1", "switch", 2, "harness", "2026-11-21T11:01:00Z");
  CHECK_FALSE(r.granted);  // used: a new switch needs a new approval
  CHECK(r.reason.find("already been used") != std::string::npos);
  CHECK(audit_verify(log).ok);
}

TEST_CASE("audit: the test bench's approver works only on a declared test-bench log, and only when asked for", "[audit]") {
  const auto real = fresh("real");
  audit_append(real, "harness", "shadow", "stage1", nlohmann::json::object(), "2026-11-21T10:00:00Z");
  CHECK_THROWS(audit_init_test_bench(real));                       // an existing log is never turned into one
  CHECK_THROWS(audit_approve_test(real, "stage1", "switch", "x"));  // nor can the test approver write to it
  CHECK_FALSE(audit_is_test_bench(real));
  // A forged test approval appended to a real log counts for nothing, even when the test bench is asked for.
  audit_append(real, "someone", "approve", "stage1/switch",
               {{"stage", "stage1"}, {"step", "switch"}, {"approvers", {"a", "b"}}, {"test_bench", true},
                {"expires_at", "2099-01-01T00:00:00Z"}});
  CHECK_FALSE(audit_use_approval(real, "stage1", "switch", 2, "h", "", true).granted);

  const auto bench = fresh("bench");
  audit_init_test_bench(bench);
  CHECK(audit_is_test_bench(bench));
  audit_approve_test(bench, "stage1", "switch", "rehearsing a switch on the test company");
  auto r = audit_use_approval(bench, "stage1", "switch", 2, "h");
  CHECK_FALSE(r.granted);  // not asked for: people's approvals only
  CHECK(r.reason.find("test bench's, not people's") != std::string::npos);
  CHECK(audit_use_approval(bench, "stage1", "switch", 2, "h", "", true).granted);
  CHECK(audit_verify(bench).ok);
}

#include <sys/resource.h>
#include <sys/wait.h>
#include <csignal>
#include <unistd.h>

using nlohmann::json;

TEST_CASE("audit: concurrent appends from several processes keep one chain", "[audit]") {
  const fs::path log = fresh("concurrent");
  audit_append(log, "setup", "start", "s", json::object());
  constexpr int kProcs = 4, kEach = 25;
  std::vector<pid_t> kids;
  for (int p = 0; p < kProcs; ++p) {
    const pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
      int bad = 0;
      for (int i = 0; i < kEach; ++i) {
        try {
          audit_append(log, "writer " + std::to_string(p), "write", "s", json{{"i", i}});
        } catch (...) {
          ++bad;
        }
      }
      _exit(bad);
    }
    kids.push_back(pid);
  }
  for (const pid_t k : kids) {
    int st = 0;
    waitpid(k, &st, 0);
    CHECK((WIFEXITED(st) && WEXITSTATUS(st) == 0));
  }
  const AuditCheck c = audit_verify(log);
  CHECK(c.ok);
  CHECK(c.entries == 1 + kProcs * kEach);
}

TEST_CASE("audit: a write that fails part-way throws and leaves the chain as it was", "[audit]") {
  const fs::path log = fresh("failed_write");
  audit_append(log, "setup", "start", "s", json::object());
  const auto size_before = fs::file_size(log);
  const pid_t pid = fork();
  REQUIRE(pid >= 0);
  if (pid == 0) {
    // The disk "fills" a few bytes into the next entry.
    std::signal(SIGXFSZ, SIG_IGN);
    rlimit rl{static_cast<rlim_t>(size_before + 16), static_cast<rlim_t>(size_before + 16)};
    setrlimit(RLIMIT_FSIZE, &rl);
    try {
      audit_append(log, "writer", "write", "s", json{{"big", std::string(4096, 'x')}});
      _exit(1);  // it claimed success
    } catch (const std::exception& e) {
      _exit(std::string(e.what()).find("nothing was appended") != std::string::npos ? 0 : 2);
    }
  }
  int st = 0;
  waitpid(pid, &st, 0);
  CHECK((WIFEXITED(st) && WEXITSTATUS(st) == 0));
  const AuditCheck c = audit_verify(log);
  CHECK(c.ok);
  CHECK(c.entries == 1);
  CHECK(fs::file_size(log) == size_before);
}
