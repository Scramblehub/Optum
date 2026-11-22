#pragma once
// How much of each service the company uses (docs/simplicity.md, "Used share"): what the recordings
// show it doing, set against what the service offers, from the description the service publishes
// about itself (an OpenAPI file, a route index, a schema endpoint; never its code).
//
// The waste that matters most is rarely a slow process: it's a service paid for in full and used for
// a sliver of what it does. So, per service with a published description:
//   - kinds of record: offered, and those the company reads or writes;
//   - operations: offered, and those the company calls;
//   - fields: for each kind of record it uses, offered, and those it sends (written or filtered by).
//     Fields only received don't count as used: a response carries every field whether anyone
//     looks at it or not;
//   - calls, and the monthly price if the deployment declares one, with its basis.
// Raw numbers, no score; the company decides what they mean.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

namespace optum {

struct UsageInputs {
  std::vector<std::pair<std::string, nlohmann::ordered_json>> specs;  // tool -> learned spec (optum infer)
  std::filesystem::path contracts;                                     // folder of <tool>.json descriptions
  nlohmann::json deployment;                                           // for each system's declared price
};

// {"rules", "services": [...least used first...], "without_a_description": [...]}. Throws IrError on
// a malformed description.
nlohmann::ordered_json build_usage(const UsageInputs& in);
std::string usage_markdown(const nlohmann::ordered_json& usage);

}  // namespace optum
