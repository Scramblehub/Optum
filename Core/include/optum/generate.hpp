#pragma once
// optum generate: a service from an approved plan, composed from the function store (docs/plans/
// generator.md, slice G3). It refuses unless two people approved this exact plan (by its hash, in
// the audit log) and every question in the plan has an answer. Every generated line traces to the
// plan (a field's source, with its support), an answer, the platform, or a store entry; the same
// plan, answers and store give byte-identical files.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct GenerateInputs {
  nlohmann::ordered_json plan;               // optum plan-service -f json
  nlohmann::json answers;                    // a person's answers, and how to reach each system
  std::filesystem::path audit_log;           // where the plan's approval is
  std::vector<std::filesystem::path> stores; // function stores (in-house entries win)
  std::filesystem::path out;                 // where the service goes
  bool test_bench = false;                   // accept the test bench's approvals (on a test-bench log only)
  std::string language = "python";           // python, or js (Node: REST and GraphQL systems, an event trigger)
};

// The plan's hash as people approve it: optum audit approve LOG --stage plan:<target> --step <hash>.
std::string plan_hash(const nlohmann::ordered_json& plan);

// Writes the service; returns what it wrote and from what. Throws IrError when it refuses (no
// approval, an unanswered question, a source it can't express), saying what's missing.
nlohmann::ordered_json generate_service(const GenerateInputs& in);

}  // namespace optum
