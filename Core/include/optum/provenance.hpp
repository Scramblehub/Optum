#pragma once
// optum provenance: where each part of a generated service comes from (docs/plans/ip-clean-room.md):
// for each plan step, its operation and the evidence for each value it sends (the plan's sources and
// support) and the line it became in the code; the function store entries copied in, with their
// origin, licence and evidence; the plan's approval; and the guard on the wall: free text in the plan
// or answers that may be a vendor's (markup, prose), flagged for review. Read from the service's own
// folder (what optum generate wrote: service.py or service.js, plan.json, answers.json).

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct ProvenanceInputs {
  std::filesystem::path service;               // the generated service's folder
  std::vector<std::filesystem::path> stores;   // function stores (for the entries' origins and licences)
  std::vector<std::string> allowed_licences;   // licences fine for the customer's use (beyond Optum's own)
  // The audit log with the plan's approvals: given, the chain is verified, the service generated again
  // from its plan.json and answers.json on those approvals, and every file compared with the folder's
  // (a file the polish log names may differ); the header's approvers must be the log's. Not given, the
  // code is matched to the plan by its header and step markers only, and the report says so.
  std::filesystem::path audit_log;
};

nlohmann::ordered_json provenance(const ProvenanceInputs& in);
std::string provenance_markdown(const nlohmann::ordered_json& report);

}  // namespace optum
