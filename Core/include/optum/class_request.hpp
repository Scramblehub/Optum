#pragma once
// optum class-request (docs/plans/polish-layer.md §4): a change the customer asks for, classed with
// its evidence, never decided silently. If it touches an existing step (a field, an order, a rule)
// of a recorded workflow, it's a polish or preference change (docs/plans/engagement.md §9): the
// steps it touches are named. If nothing the recordings show does anything like it, it's a feature
// service, built by people and priced apart: every workflow searched is listed. In between (one
// word in common), it's unclear, and a person decides with the closest steps shown.
//
// The match is on words, deterministic: the request's words (lower-cased, singular, common words
// dropped) against each step's: its action, its resource, its fields (from the model's workflows
// and, when given, the stage's plans).

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct ClassRequestInputs {
  std::string request;                          // the change asked for, in the customer's words
  nlohmann::json model;                         // optum model -f json (its workflows)
  std::vector<std::filesystem::path> services;  // generated services (their plans' steps and fields)
};

nlohmann::ordered_json class_request(const ClassRequestInputs& in);
std::string class_request_markdown(const nlohmann::ordered_json& r);

}  // namespace optum
