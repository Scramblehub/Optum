#pragma once
// Templating a recorded path (/orders/123 -> /orders/{}): what an id looks like, and the parents under
// which learn_id_parents found business-style ids. Shared by infer (which learns them) and the activity
// log (which only templates), so the app doesn't need the whole of infer. template_path is declared in
// optum/infer.hpp.
#include <set>
#include <string>
#include <string_view>

namespace optum {
bool id_segment(std::string_view s);
std::set<std::string>& id_parents();
bool business_id_candidate(std::string_view s);
std::string template_path(std::string_view path);
}  // namespace optum
