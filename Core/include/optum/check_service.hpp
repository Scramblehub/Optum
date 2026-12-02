#pragma once
// optum check-service: the security part of the gate a service passes before it runs
// (docs/plans/end-goal-gaps.md, gap 6: generated code carries more flaws, so the gate must catch them).
// On a service's source (Python and JavaScript; generated or written by hand):
//   secrets       key shapes (cloud, payments, chat, source hosting), private keys, and passwords or
//                 tokens written as literals: secrets come from the environment, never the code
//   dangerous     eval/exec, a shell with interpolation, unsafe deserialisation, TLS verification off,
//                 SQL built from strings into execute/query
//   dependencies  modules imported from outside the allowed list (the standard library and what the
//                 function store's clients need): each one to review (supply chain); offline, so no
//                 vulnerability database is consulted, and the report says so
// Each finding: its file, line, rule and the line's text (a secret's value masked).

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct CheckServiceInputs {
  std::filesystem::path dir;                  // the service's folder
  std::vector<std::string> allowed_modules;   // more modules allowed (beyond the standard library and the store's)
};

// {"files", "findings": [{file, line, rule, kind, text}], "passed": bool, "not_checked": [...]}
nlohmann::ordered_json check_service(const CheckServiceInputs& in);
std::string check_service_markdown(const nlohmann::ordered_json& report);

}  // namespace optum
