#pragma once
// The structure check (docs/plans/polish-layer.md §2): a polish change that only renames or moves
// must leave the system graph the same apart from names and places. Two graphs (before and after)
// are compared with the company's own names and files set aside: each own function or type is
// known by its shape (what it calls, reads, writes and sends to, and what calls it, to a depth of
// four), while what's outside the code (an endpoint, a table, a library) keeps its identity, since
// that is behaviour. Modules and imports are places, and don't count.
//   same: true      only names and places changed; each rename and move listed
//   same: false     a behaviour change: what is only before, what is only after; the replay must
//                   agree before it can be approved

#include <nlohmann/json.hpp>
#include <string>

#include "optum/ir.hpp"

namespace optum {

nlohmann::ordered_json structure_diff(const Graph& before, const Graph& after);
std::string structure_markdown(const nlohmann::ordered_json& report);

}  // namespace optum
