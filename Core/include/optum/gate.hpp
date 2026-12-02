#pragma once
// optum gate: the gate as one command (docs/plans/polish-layer.md §1). Deterministic checks on a
// generated service, before any model sees it; a failure sends it back to Optum with the failure
// named (fix the generator, the store or the plan, never the output by hand). Each check:
//   plan        every plan step in the code, the code from this plan, and no step in the code that
//               the plan doesn't have (provenance)
//   contracts   every write the code makes (POST, PUT, PATCH, DELETE to a system) is a plan step's
//   standards   the platform standards: idempotency (a claim), an audit, transactions, and every
//               migration with its way down
//   secrets     keys, tokens and passwords in the source (optum check-service), and personal data
//               (email addresses) in the code or its fixtures
//   security    dangerous calls and unreviewed dependencies (optum check-service)
//   syntax      the language's own compiler reads every file (python3 -m py_compile, node --check)
//   provenance  every store entry's origin and licence, and no vendor text across the wall
//   replay      every recorded case equivalent (optum replay run's report, when given)
//   hooks       /health, /ready and /metrics served, structured logs and security events emitted: in the
//               code, then run (the service started on a stand-in platform, in a clean environment,
//               and probed: the three hooks answer, an unknown path is 404, a malformed event 400,
//               and each logs its security event)
// Each check: pass, fail (with its findings), or not run (with why). The gate passes when none fails.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct GateInputs {
  std::filesystem::path service;                // the generated service's folder
  std::vector<std::filesystem::path> stores;    // function stores, for provenance
  std::vector<std::string> allowed_licences;    // beyond Optum's own
  std::vector<std::string> allowed_modules;     // beyond the standard library and the store's
  std::filesystem::path replay_report;          // optum replay run -f json (optional)
  std::filesystem::path audit_log;              // the plan's approvals: provenance regenerates and compares (optional)
};

nlohmann::ordered_json gate(const GateInputs& in);
std::string gate_markdown(const nlohmann::ordered_json& report);

}  // namespace optum
