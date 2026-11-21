#pragma once
// optum suite: the builder's suite (docs/plans/builders-suite.md): what the person building the
// company's screens needs, generated from what Optum learned, so they never reverse-engineer the
// back end and never build a screen nobody uses:
//
//   index.html       what's used today (each operation, how often, by whom), the entities and their
//                    fields, each lifecycle with the actions possible in each state, what's never used
//   openapi.json     the REST operations in use, as OpenAPI 3.1 (request and response fields, typed)
//   types.ts         a TypeScript interface per entity
//   mock_server.py   a local mock back end over data.json (pseudonymised records only), refusing any
//   data.json        status change never seen (the learned lifecycle)
//   suite.json       index.html's data on its own, for a front end built on the suite

#include <filesystem>
#include <map>
#include <nlohmann/json.hpp>
#include <string>

namespace optum {

struct SuiteInputs {
  nlohmann::ordered_json model;       // optum model -f json (never-used components, capabilities)
  std::filesystem::path recordings;   // recorded traffic
  std::string template_html;          // the page template; empty: the one compiled in (optum serve --dev-template)
};

// The suite's files: name -> content.
std::map<std::string, std::string> build_suite(const SuiteInputs& in);

}  // namespace optum
