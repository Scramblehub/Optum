#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "optum/audit.hpp"
#include "optum/ir.hpp"
#include "optum/retention.hpp"

using namespace optum;
namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

const double NOW = *parse_iso_time("2026-11-21T12:00:00Z");

fs::path fresh_dir(const char* name) {
  const fs::path d = fs::temp_directory_path() / (std::string("optum_ret_") + name);
  fs::remove_all(d);
  fs::create_directories(d);
  return d;
}

std::string rec(const std::string& tool, const std::string& started, const std::string& ua = "curl/8") {
  json r = {{"recording_version", "0.1"}, {"tool", tool}, {"path", "/x"},
            {"request", {{"headers", {{"User-Agent", ua}}}, {"body", "person-" + started}}}};
  if (!started.empty()) r["started"] = started;
  return r.dump();
}

void write(const fs::path& p, const std::vector<std::string>& lines) {
  std::ofstream out(p);
  for (const auto& l : lines) out << l << "\n";
}

std::vector<std::string> read_lines(const fs::path& p) {
  std::ifstream in(p);
  std::vector<std::string> out;
  for (std::string l; std::getline(in, l);) out.push_back(l);
  return out;
}

struct Fixture {
  fs::path dir, log;
  explicit Fixture(const char* name) : dir(fresh_dir(name)), log(dir.parent_path() / (std::string("optum_ret_") + name + ".audit")) {
    fs::remove(log);
    write(dir / "accounting.jsonl", {rec("accounting", "2026-11-20T10:00:00.250Z"), rec("accounting", "2026-09-01T10:00:00Z"),
                                      rec("accounting", "garbage-time"), rec("accounting", "2026-08-01T00:00:00+01:00")});
    write(dir / "shop.jsonl", {rec("shop", "2026-11-21T08:00:00Z", "Mozilla/5.0 (Alice-App)"),
                               rec("shop", "2026-10-01T08:00:00Z", "Mozilla/5.0 (Alice-App)"), rec("shop", "2026-10-02T08:00:00Z")});
  }
};

}  // namespace

TEST_CASE("parse_iso_time handles fractions, offsets and dates") {
  CHECK(*parse_iso_time("1970-01-01T00:00:00Z") == 0);
  CHECK(*parse_iso_time("1970-01-02") == 86400);
  CHECK(*parse_iso_time("1970-01-01T01:00:00+01:00") == 0);
  CHECK(*parse_iso_time("1970-01-01T00:00:00.5Z") == 0.5);
  CHECK_FALSE(parse_iso_time("yesterday"));
  CHECK_FALSE(parse_iso_time("2026-13-01"));
}

TEST_CASE("expire removes records older than the period, keeps untimed ones and counts them") {
  Fixture f("expire");
  RetentionSelector sel;
  sel.keep_days = 30;
  const auto rep = recordings_apply(f.dir, f.log, "recordings.expire", sel, false, "tester", NOW);
  CHECK(rep["total_removed"] == 4);  // accounting: 09-01, 08-01; shop: 10-01, 10-02
  CHECK(rep["total_kept_untimed"] == 1);
  CHECK(read_lines(f.dir / "accounting.jsonl").size() == 2);  // recent + untimed
  const auto shop = read_lines(f.dir / "shop.jsonl");
  CHECK(shop.size() == 1);
  for (const auto& l : read_lines(f.dir / "accounting.jsonl")) CHECK(l.find("2026-09-01") == std::string::npos);
  CHECK(fs::exists(f.dir / "accounting.jsonl"));
  CHECK_FALSE(fs::exists(f.dir / ".accounting.jsonl.optum-tmp"));
}

TEST_CASE("dry run changes nothing and writes no audit entry") {
  Fixture f("dry");
  const auto before = read_lines(f.dir / "accounting.jsonl");
  RetentionSelector sel;
  sel.keep_days = 1;
  const auto rep = recordings_apply(f.dir, f.log, "recordings.expire", sel, true, "tester", NOW);
  CHECK(rep["total_removed"] > 0);
  CHECK(read_lines(f.dir / "accounting.jsonl") == before);
  CHECK_FALSE(fs::exists(f.log));
}

TEST_CASE("delete by tool, client, time, and all") {
  SECTION("tool") {
    Fixture f("del_tool");
    RetentionSelector sel;
    sel.tool = "shop";
    recordings_apply(f.dir, f.log, "recordings.delete", sel, false, "tester", NOW);
    CHECK(read_lines(f.dir / "shop.jsonl").empty());
    CHECK(read_lines(f.dir / "accounting.jsonl").size() == 4);
  }
  SECTION("client, from the User-Agent") {
    Fixture f("del_client");
    RetentionSelector sel;
    sel.client = "alice-app";
    const auto rep = recordings_apply(f.dir, f.log, "recordings.delete", sel, false, "tester", NOW);
    CHECK(rep["total_removed"] == 2);
    CHECK(read_lines(f.dir / "shop.jsonl").size() == 1);
  }
  SECTION("before a time") {
    Fixture f("del_before");
    RetentionSelector sel;
    sel.before = "2026-10-01T12:00:00Z";
    const auto rep = recordings_apply(f.dir, f.log, "recordings.delete", sel, false, "tester", NOW);
    CHECK(rep["total_removed"] == 3);  // 2026-09-01, 2026-08-01, 2026-10-01
    CHECK(rep["total_kept_untimed"] == 1);
  }
  SECTION("all") {
    Fixture f("del_all");
    RetentionSelector sel;
    sel.all = true;
    recordings_apply(f.dir, f.log, "recordings.delete", sel, false, "tester", NOW);
    CHECK(read_lines(f.dir / "accounting.jsonl").empty());
    CHECK(read_lines(f.dir / "shop.jsonl").empty());
  }
  SECTION("nothing selected is refused") {
    Fixture f("del_none");
    CHECK_THROWS_AS(recordings_apply(f.dir, f.log, "recordings.delete", RetentionSelector{}, false, "tester", NOW), IrError);
  }
}

TEST_CASE("the proof entry lists hashes, counts and file hashes before and after") {
  Fixture f("proof");
  const std::string before_text = [&] {
    std::ifstream in(f.dir / "shop.jsonl");
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
  }();
  RetentionSelector sel;
  sel.tool = "shop";
  const auto rep = recordings_apply(f.dir, f.log, "recordings.delete", sel, false, "tester", NOW);
  const auto check = audit_verify(f.log);
  REQUIRE(check.ok);
  CHECK(check.entries == 1);  // exactly one entry per run
  CHECK(rep["audit_entry"]["hash"] == check.head);
  std::ifstream in(f.log);
  std::string line;
  std::getline(in, line);
  const auto e = json::parse(line);
  CHECK(e["action"] == "recordings.delete");
  CHECK(e["actor"] == "tester");
  json shop;
  for (const auto& x : e["detail"]["files"])
    if (x["file"] == "shop.jsonl") shop = x;
  REQUIRE(shop.contains("removed"));
  CHECK(shop["removed"] == 3);
  CHECK(shop["removed_line_sha256"].size() == 3);
  CHECK(shop["file_sha256_before"] == sha256_hex(before_text));
  CHECK(shop["file_sha256_after"] == sha256_hex(""));
  CHECK(shop["removed_line_sha256"].at(0).get<std::string>().size() == 64);
  CHECK(shop["removed_root_sha256"].get<std::string>().size() == 64);
  // Untouched file: before == after, nothing removed.
  for (const auto& x : e["detail"]["files"])
    if (x["file"] == "accounting.jsonl") {
      CHECK(x["removed"] == 0);
      CHECK(x["file_sha256_before"] == x["file_sha256_after"]);
    }
  // No removed content in the log.
  std::ifstream raw(f.log);
  std::ostringstream all;
  all << raw.rdbuf();
  CHECK(all.str().find("person-") == std::string::npos);
}

TEST_CASE("verify-deleted passes after a deletion and catches a re-inserted line") {
  Fixture f("verify");
  const auto victim = read_lines(f.dir / "shop.jsonl").at(1);
  RetentionSelector sel;
  sel.tool = "shop";
  recordings_apply(f.dir, f.log, "recordings.delete", sel, false, "tester", NOW);
  auto ok = recordings_verify_deleted(f.dir, f.log);
  CHECK(ok.ok);
  CHECK(ok.hashes_checked == 3);
  {
    std::ofstream out(f.dir / "shop.jsonl", std::ios::app);
    out << victim << "\n";
  }
  const auto bad = recordings_verify_deleted(f.dir, f.log);
  CHECK_FALSE(bad.ok);
  REQUIRE(bad.problems.size() == 1);
  CHECK(bad.problems[0].find("present again") != std::string::npos);
  // Even moved to another file.
  fs::remove(f.dir / "shop.jsonl");
  write(f.dir / "other.jsonl", {victim});
  CHECK_FALSE(recordings_verify_deleted(f.dir, f.log).ok);
}

TEST_CASE("a broken audit log is refused and nothing is touched") {
  Fixture f("broken");
  RetentionSelector sel;
  sel.all = true;
  recordings_apply(f.dir, f.log, "recordings.delete", sel, false, "tester", NOW);
  write(f.dir / "shop.jsonl", {rec("shop", "2026-01-01T00:00:00Z")});
  {  // tamper: edit the log
    std::ifstream in(f.log);
    std::ostringstream s;
    s << in.rdbuf();
    std::string t = s.str();
    t.replace(t.find("tester"), 6, "mallory");
    std::ofstream out(f.log);
    out << t;
  }
  CHECK_THROWS_AS(recordings_apply(f.dir, f.log, "recordings.delete", sel, false, "tester", NOW), IrError);
  CHECK_THROWS_AS(recordings_apply(f.dir, f.log, "recordings.delete", sel, true, "tester", NOW), IrError);
  CHECK_THROWS_AS(recordings_verify_deleted(f.dir, f.log), IrError);
  CHECK(read_lines(f.dir / "shop.jsonl").size() == 1);
}

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

TEST_CASE("parse_iso_time refuses impossible dates, trailing text and offsets out of range") {
  CHECK_FALSE(parse_iso_time("2026-02-31"));               // no 31 February
  CHECK_FALSE(parse_iso_time("2026-04-31T00:00:00Z"));
  CHECK_FALSE(parse_iso_time("2023-02-29"));               // not a leap year
  CHECK(parse_iso_time("2024-02-29"));                     // a leap year
  CHECK_FALSE(parse_iso_time("2026-01-01xyz"));
  CHECK_FALSE(parse_iso_time("2026-01-01T10:00:00Zjunk"));
  CHECK_FALSE(parse_iso_time("2026-01-01T10:00:00+01:00junk"));
  CHECK_FALSE(parse_iso_time("2026-01-01T10:00:00+15:00"));
  CHECK_FALSE(parse_iso_time("2026-01-01T10:00:00+01:60"));
  CHECK_FALSE(parse_iso_time("2026-01-01T24:00:00Z"));
}

TEST_CASE("a symlink planted where the staging file used to go isn't followed") {
  Fixture f("symlink");
  const fs::path victim = f.dir.parent_path() / "optum_ret_victim.txt";
  write(victim, {"keep me"});
  for (const char* name : {"accounting.jsonl", "shop.jsonl"})
    fs::create_symlink(victim, f.dir / (std::string(".") + name + ".optum-tmp"));
  RetentionSelector sel;
  sel.keep_days = 30;
  recordings_apply(f.dir, f.log, "recordings.expire", sel, false, "tester", NOW);
  CHECK(read_lines(victim) == std::vector<std::string>{"keep me"});
  CHECK(read_lines(f.dir / "accounting.jsonl").size() == 2);
}

namespace {
// The writers' protocol (testco/observe/recording_lock.py): append one line under the lock, reopening if
// the path was swapped meanwhile.
void locked_append(const fs::path& p, const std::string& line) {
  for (;;) {
    const int fd = ::open(p.c_str(), O_WRONLY | O_APPEND | O_CREAT, 0644);
    ::flock(fd, LOCK_EX);
    struct stat a{}, b{};
    ::fstat(fd, &a);
    const bool same = ::stat(p.c_str(), &b) == 0 && a.st_ino == b.st_ino;
    if (same) {
      const std::string text = line + "\n";
      (void)!::write(fd, text.data(), text.size());
    }
    ::close(fd);
    if (same) return;
  }
}
}  // namespace

TEST_CASE("lines appended while retention runs aren't lost") {
  Fixture f("concurrent");
  constexpr int kLines = 300;
  const pid_t pid = fork();
  REQUIRE(pid >= 0);
  if (pid == 0) {
    for (int i = 0; i < kLines; ++i) locked_append(f.dir / "shop.jsonl", rec("shop", "2026-11-21T09:00:00Z", "writer-" + std::to_string(i)));
    _exit(0);
  }
  RetentionSelector sel;
  sel.keep_days = 30;
  for (int run = 0; run < 20; ++run) recordings_apply(f.dir, f.log, "recordings.expire", sel, false, "tester", NOW);
  int st = 0;
  waitpid(pid, &st, 0);
  recordings_apply(f.dir, f.log, "recordings.expire", sel, false, "tester", NOW);
  int written = 0;
  for (const auto& l : read_lines(f.dir / "shop.jsonl")) written += l.find("writer-") != std::string::npos;
  CHECK(written == kLines);
  CHECK(audit_verify(f.log).ok);
}
