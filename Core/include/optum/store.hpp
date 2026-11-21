#pragma once
// optum store: functions known to work, kept with their evidence, for the generator to copy
// (docs/plans/generator.md, "The function store"; slice G2).
//
// An entry is a folder: code (the function, with the imports it needs), cases.json (inputs and
// the outputs the code gives for them: its behaviour, pinned), and entry.json (name, language,
// origin and licence, every source it was found at with a content hash, the evidence that the
// copies agree, where it's used). In-house code (the company's or Optum's) ranks before third-party
// code. Harvesting runs the company's code on example inputs (a rehearse-phase step), so only pure
// functions are taken: nothing that calls another system, reads a file or keeps state.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "optum/diagnose.hpp"
#include "optum/ir.hpp"

namespace optum {

struct HarvestInputs {
  const Graph* graph = nullptr;
  const Diagnosis* diagnosis = nullptr;
  std::filesystem::path source_root;   // the analysed code
  std::filesystem::path recordings;    // optional: example inputs, from pseudonymised records only
  std::filesystem::path store;         // the store folder
  std::string python = "python3";
};

// Harvests the duplicated pure helpers diagnose found into the store; returns what it did, per
// finding: {"added": [...], "skipped": [{"function", "reason"}]}.
nlohmann::ordered_json store_harvest(const HarvestInputs& in);

// The store's entries, in-house first: [{name, language, origin, sources, cases, path}].
nlohmann::ordered_json store_list(const std::filesystem::path& store);

// Re-runs every entry's cases and re-hashes its sources (relative to `code_root` if given):
// {"entries": [{name, cases_ok, cases, stale_sources: [...]}], "ok": bool}.
nlohmann::ordered_json store_verify(const std::filesystem::path& store, const std::filesystem::path& code_root,
                                    const std::string& python = "python3");

}  // namespace optum
