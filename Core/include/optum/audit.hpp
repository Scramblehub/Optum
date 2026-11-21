#pragma once
// optum audit: an append-only, hash-chained log of what Optum does, and the approvals a change
// to production needs (docs/plans/access-and-permissions.md, "Approvals, audit and the way out").
//
// Each entry is one JSON line: {"seq", "at", "actor", "action", "subject", "detail", "prev",
// "hash"}, where hash = SHA-256 of prev + the entry's other fields (keys sorted). Editing,
// deleting or reordering a line breaks the chain from there on. The chain proves nothing about
// its own end: anyone able to rewrite the whole file can rewrite the hashes too, so the head (the
// last hash) is kept somewhere else as well (the company's log store), and checked against it.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace optum {

std::string sha256_hex(std::string_view data);

struct AuditCheck {
  bool ok = true;
  std::size_t entries = 0;
  std::string head;     // the last entry's hash ("" for an empty log)
  std::string problem;  // the first break: "line 7: hash doesn't match its content"
};

// Appends an entry; returns it (with seq, prev and hash). Refuses (IrError) to append to a
// broken chain, so a tampered log is noticed at the next write, not only when someone checks.
nlohmann::json audit_append(const std::filesystem::path& log, const std::string& actor, const std::string& action,
                            const std::string& subject, const nlohmann::json& detail, const std::string& at = "");

AuditCheck audit_verify(const std::filesystem::path& log);

// An approval: `approvers` (distinct names) allow `step` of `stage`, for `valid_hours`.
nlohmann::json audit_approve(const std::filesystem::path& log, const std::string& stage, const std::string& step,
                             const std::vector<std::string>& approvers, const nlohmann::json& checks,
                             double valid_hours = 24, const std::string& at = "");

struct ApprovalResult {
  bool granted = false;
  std::string reason;       // why not, or which approval was used
  std::string approval;     // the hash of the approval used
};

// Is there an unused, unexpired approval for this step, by at least `min_approvers` distinct
// people, in an unbroken log? If so, it is used: an entry recording that the step ran under it
// is appended, and the same approval can't be used again.
ApprovalResult audit_use_approval(const std::filesystem::path& log, const std::string& stage, const std::string& step,
                                  std::size_t min_approvers, const std::string& actor, const std::string& at = "");

}  // namespace optum
