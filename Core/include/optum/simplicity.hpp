#pragma once
// Simplicity, measured (Optum-concept.md 3.4; the v0.3 gate): the before/after numbers of a stage,
// computed from evidence. Part of optum model's output, and compared between two saved models.
//
// Four figures, each with its evidence kinds (declared, observed, static) and the inputs it rests
// on (by content hash, as the rest of the model):
//   - services paid for: systems the deployment declares as subscriptions, and whether each was
//     used in the recorded window;
//   - places a customer is kept: from the recordings only, the systems holding the same person,
//     followed by the email token (pseudonymised values stay consistent across tools);
//   - lines of glue: non-blank, non-comment lines of the components that exchange data with more
//     than one system (automation flows counted by their nodes, apart);
//   - integrations: (component, system) pairs observed, and system-to-system data paths.
// docs/simplicity.md has the rules and a worked example.

#include <filesystem>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

// Bumped when a rule changes: two models are only compared under the same rules.
inline constexpr const char* kSimplicityRules = "1";

struct LineCount {
  long long code = 0, comment = 0, blank = 0;
  std::string language;  // python, c-like, hash, other (other: every non-blank line is code)
};

// Code, comment and blank lines of a source file, by its extension. Comments: whole lines that are
// only a comment (# or //, /* ... */ blocks); in Python, also strings that stand as statements
// (docstrings). A comment after code leaves the line code.
LineCount count_lines(const std::filesystem::path& file);

struct SimplicityInputs {
  // The model's components, as build_model writes them (id, frontend, trigger, dependents,
  // operations with system, access, evidence and calls_seen).
  nlohmann::ordered_json components = nlohmann::ordered_json::array();
  std::map<std::string, std::vector<std::filesystem::path>> files;  // component -> its source files
  std::map<std::string, long long> steps;                           // automation flow -> its nodes
  std::filesystem::path deployment;                                 // required
  std::filesystem::path recordings;                                 // optional
  nlohmann::ordered_json window = nlohmann::ordered_json::array({nullptr, nullptr});
};

// Throws IrError on a malformed deployment (subscription not true/false, retired not a date) or
// unreadable recordings.
nlohmann::ordered_json build_simplicity(const SimplicityInputs& in);
std::string simplicity_markdown(const nlohmann::ordered_json& simplicity);

// Two saved models' figures side by side: {"comparable", "problems", "warnings", "before",
// "after", "figures": [{name, unit, before, after, change, evidence}]}. A problem means the
// figures can't be set against each other (different rules, one side without recordings, people
// unobservable on one side only); a warning means they can, with care (windows of very
// different lengths, overlapping windows, systems declared on one side only).
nlohmann::ordered_json compare_models(const nlohmann::ordered_json& before, const nlohmann::ordered_json& after);
std::string comparison_markdown(const nlohmann::ordered_json& comparison);

}  // namespace optum
