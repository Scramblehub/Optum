#include "optum/http.hpp"

#include <map>
#include <vector>

#include "optum/ir.hpp"

#include <cctype>

namespace optum {

std::string http_node_id(std::string_view url) {
  const auto scheme_end = url.find("://");
  if (scheme_end == std::string_view::npos) return "";
  const std::string_view scheme = url.substr(0, scheme_end);
  if (scheme != "http" && scheme != "https") return "";
  std::string_view rest = url.substr(scheme_end + 3);
  rest = rest.substr(0, rest.find_first_of("?#"));

  const auto slash = rest.find('/');
  std::string_view host = rest.substr(0, slash);
  std::string_view path = slash == std::string_view::npos ? "" : rest.substr(slash);
  if (host.empty() || host.find("{}") != std::string_view::npos) return "";
  if ((scheme == "https" && host.ends_with(":443")) || (scheme == "http" && host.ends_with(":80"))) {
    host = host.substr(0, host.rfind(':'));
  }
  while (path.size() > 1 && path.back() == '/') path.remove_suffix(1);
  if (path == "/") path = "";

  std::string id = "http:";
  for (char c : host) id += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  id += path;
  return id;
}

std::size_t join_routes(Graph& g) {
  // The routes: hostless endpoints a route decorator declared, and the handlers each triggers.
  std::map<std::string, std::vector<std::pair<NodeIndex, nlohmann::json>>> handlers;  // path -> (handler, methods)
  for (const auto& e : g.edges()) {
    const Node& from = g.node(e.from);
    if (e.kind != EdgeKind::Triggers || !from.id.starts_with("http:/") || !from.attrs.value("route", false)) continue;
    handlers[from.id.substr(5)].emplace_back(e.to, e.attrs.value("methods", nlohmann::json::array()));
  }
  if (handlers.empty()) return 0;
  std::vector<Edge> added;
  for (NodeIndex i = 0; i < g.nodes().size(); ++i) {
    const std::string& id = g.node(i).id;
    if (!id.starts_with("http:") || id.starts_with("http:/")) continue;
    const auto slash = id.find('/', 5);
    const auto it = handlers.find(slash == std::string::npos ? "/" : id.substr(slash));
    if (it == handlers.end()) continue;
    for (const auto& [h, methods] : it->second) {
      Edge e;
      e.from = i;
      e.to = h;
      e.kind = EdgeKind::Triggers;
      e.confidence = Confidence::Inferred;
      e.frontend = "join";
      e.attrs = {{"methods", methods}, {"via", "the path matches the app's route; the host isn't known statically"}};
      added.push_back(std::move(e));
    }
  }
  for (auto& e : added) g.add_edge(std::move(e));
  return added.size();
}

}  // namespace optum
