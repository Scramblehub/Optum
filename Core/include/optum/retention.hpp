#pragma once
// optum recordings: keep recordings for a set period, delete them on request, and prove it
// (docs/plans/access-and-permissions.md, "Retention and deletion with proof").
//
// A recording folder holds <tool>.jsonl files, one exchange per line, each with a "started" ISO
// time. A run removes the selected lines, rewrites each touched file atomically (temp file in the
// same folder, fsync, rename) and appends ONE entry to the hash-chained audit log, which lists per
// file: how many records were removed, the SHA-256 of each removed line, a root hash over the
// sorted line hashes, and the file's SHA-256 before and after. No removed content goes into the
// log, only hashes. `recordings_verify_deleted` re-checks that none of those lines is back.
//
// Limits a tool can't remove: copies outside the folder (backups, snapshots, SSD remanence). The
// company's own backups must expire too.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace optum {

struct RetentionSelector {
  std::optional<double> keep_days;    // expire: remove records started more than this long ago
  std::optional<std::string> tool;    // the record's "tool" (or the file's name without .jsonl)
  std::optional<std::string> before;  // ISO time: remove records started before it
  std::optional<std::string> client;  // substring of the record's "client", or its User-Agent header
  bool all = false;                   // everything
};

// Seconds since the epoch for an ISO 8601 time ("2026-11-19T20:01:02.123Z", an offset, or a date
// alone); nullopt if it isn't one.
std::optional<double> parse_iso_time(const std::string& t);

// Applies the selector (conditions are ANDed) to every *.jsonl in `dir`. Unless `dry_run`, rewrites
// the files and appends the audit entry. Throws IrError if the audit log is broken (nothing is
// touched) or the folder is missing. Returns the report (the audit entry's detail, plus
// "audit_entry" when one was written). `now` is seconds since the epoch (0 = the clock).
nlohmann::json recordings_apply(const std::filesystem::path& dir, const std::filesystem::path& audit_log,
                                const std::string& action, const RetentionSelector& sel, bool dry_run,
                                const std::string& actor, double now = 0);

struct DeletionCheck {
  bool ok = true;
  std::size_t entries = 0;  // recordings entries in the audit log
  std::size_t hashes_checked = 0;
  std::vector<std::string> problems;
};

// For every recordings entry in the (unbroken) audit log: none of its removed line hashes occurs in
// any file of `dir`, and each file's root hash matches its list. Throws IrError if the log is broken.
DeletionCheck recordings_verify_deleted(const std::filesystem::path& dir, const std::filesystem::path& audit_log);

}  // namespace optum
