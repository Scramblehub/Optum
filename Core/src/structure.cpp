// The structure check: two graphs equal apart from names and places (structure.hpp).
#include "optum/structure.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <sstream>

namespace optum {
namespace {

using ojson = nlohmann::ordered_json;

bool own(const Node& n) { return n.loc.has_value() && !n.loc->file.empty(); }

bool place_edge(EdgeKind k) { return k == EdgeKind::Imports || k == EdgeKind::Defines; }

// The attributes that change behaviour, counted in a shape: on an edge, the HTTP method, the methods a
// route takes, the body fields sent, the columns and keys touched, the protocol; on a node, its route and
// protocol. Left out, as how a fact was found rather than what it is: via, also_via, candidates,
// confidence notes, references from tests, and the like.
const char* const kEdgeAttrs[] = {"method", "methods", "fields", "columns", "keys", "protocol"};
const char* const kNodeAttrs[] = {"route", "protocol"};

std::string attrs_sig(const nlohmann::json& attrs, const char* const* keys, std::size_t n) {
  if (!attrs.is_object()) return "";
  std::string out;
  for (std::size_t i = 0; i < n; ++i) {
    if (!attrs.contains(keys[i])) continue;
    nlohmann::json v = attrs[keys[i]];
    if (v.is_array()) {  // a set: its order isn't behaviour
      std::vector<std::string> xs;
      for (const auto& x : v) xs.push_back(x.dump());
      std::sort(xs.begin(), xs.end());
      v = xs;
    }
    out += std::string(keys[i]) + "=" + v.dump() + ";";
  }
  return out.empty() ? "" : "{" + out + "}";
}

struct Shapes {
  std::vector<NodeIndex> nodes;              // the nodes that count
  std::map<NodeIndex, std::string> label;    // each one's final label
};

Shapes shapes(const Graph& g) {
  Shapes s;
  std::set<NodeIndex> keep;
  for (NodeIndex i = 0; i < g.nodes().size(); ++i)
    if (own(g.node(i)) && g.node(i).kind != NodeKind::Module && g.node(i).kind != NodeKind::Program) keep.insert(i);
  for (const auto& e : g.edges())  // what's outside the code, as far as the own code reaches it
    if (!place_edge(e.kind) && keep.count(e.from) && !own(g.node(e.to))) keep.insert(e.to);
  s.nodes.assign(keep.begin(), keep.end());
  std::map<NodeIndex, std::vector<std::pair<std::string, NodeIndex>>> adj;  // node -> (edge kind and direction, neighbour)
  for (const auto& e : g.edges()) {
    if (place_edge(e.kind) || !keep.count(e.from) || !keep.count(e.to)) continue;
    const std::string k = std::string(to_string(e.kind)) + attrs_sig(e.attrs, kEdgeAttrs, std::size(kEdgeAttrs));
    adj[e.from].emplace_back(">" + k, e.to);
    adj[e.to].emplace_back("<" + k, e.from);
  }
  std::map<NodeIndex, std::string> label;
  for (const NodeIndex i : keep) {
    const Node& n = g.node(i);
    label[i] = std::string(to_string(n.kind)) + (own(n) ? "" : ":" + n.id) + attrs_sig(n.attrs, kNodeAttrs, std::size(kNodeAttrs));
  }
  for (int round = 0; round < 4; ++round) {
    std::map<NodeIndex, std::string> next;
    for (const NodeIndex i : keep) {
      std::vector<std::string> around;
      for (const auto& [k, j] : adj[i]) around.push_back(k + "(" + label[j] + ")");
      std::sort(around.begin(), around.end());
      std::string all = label[i] + "[";
      for (const auto& a : around) all += a + ",";
      all += "]";
      // Kept short: a hash of the whole, the outside identity in clear for the report.
      std::ostringstream h;
      h << std::hex << std::hash<std::string>{}(all);
      next[i] = (own(g.node(i)) ? std::string(to_string(g.node(i).kind)) : label[i].substr(0, label[i].find('#'))) + "#" + h.str();
    }
    label = std::move(next);
  }
  s.label = std::move(label);
  return s;
}

ojson describe(const Graph& g, NodeIndex i) {
  const Node& n = g.node(i);
  ojson d = {{"id", n.id}, {"kind", std::string(to_string(n.kind))}};
  if (n.loc) d["at"] = n.loc->file + ":" + std::to_string(n.loc->line);
  return d;
}

}  // namespace

ojson structure_diff(const Graph& before, const Graph& after) {
  const Shapes a = shapes(before), b = shapes(after);
  std::map<std::string, std::vector<NodeIndex>> by_a, by_b;
  for (const auto i : a.nodes) by_a[a.label.at(i)].push_back(i);
  for (const auto i : b.nodes) by_b[b.label.at(i)].push_back(i);
  ojson renamed = ojson::array(), moved = ojson::array(), only_before = ojson::array(), only_after = ojson::array();
  for (const auto& [l, xs] : by_a) {
    const auto it = by_b.find(l);
    const std::size_t m = it == by_b.end() ? 0 : it->second.size();
    if (xs.size() == 1 && m == 1) {  // one each: the same thing, perhaps renamed or moved
      const Node& x = before.node(xs[0]);
      const Node& y = after.node(it->second[0]);
      if (!own(x)) continue;
      if (x.name != y.name) renamed.push_back({{"before", x.id}, {"after", y.id}});
      if (x.loc && y.loc && x.loc->file != y.loc->file) moved.push_back({{"what", y.id}, {"from", x.loc->file}, {"to", y.loc->file}});
    }
    for (std::size_t k = m; k < xs.size(); ++k) only_before.push_back(describe(before, xs[k]));
  }
  for (const auto& [l, ys] : by_b) {
    const auto it = by_a.find(l);
    const std::size_t m = it == by_a.end() ? 0 : it->second.size();
    for (std::size_t k = m; k < ys.size(); ++k) only_after.push_back(describe(after, ys[k]));
  }
  // What's outside the code, by identity: the plainest statement of a behaviour change.
  std::set<std::string> out_a, out_b;
  for (const auto i : a.nodes)
    if (!own(before.node(i))) out_a.insert(before.node(i).id);
  for (const auto i : b.nodes)
    if (!own(after.node(i))) out_b.insert(after.node(i).id);
  ojson outside_gone = ojson::array(), outside_new = ojson::array();
  for (const auto& x : out_a)
    if (!out_b.count(x)) outside_gone.push_back(x);
  for (const auto& x : out_b)
    if (!out_a.count(x)) outside_new.push_back(x);
  const bool same = only_before.empty() && only_after.empty();
  ojson out = ojson::object();
  out["same"] = same;
  out["verdict"] = same ? "names and places only: the behaviour is the same"
                        : "a behaviour change: the replay must agree before it can be approved";
  out["counted"] = {{"before", a.nodes.size()}, {"after", b.nodes.size()}};
  out["outside_no_longer_reached"] = outside_gone;
  out["outside_newly_reached"] = outside_new;
  out["renamed"] = renamed;
  out["moved"] = moved;
  out["only_before"] = only_before;
  out["only_after"] = only_after;
  out["rule"] = "own functions and types known by their shape (calls, reads, writes, sends, four deep, each with what it does: "
                "the method, the fields sent, the columns and keys, the protocol, a route's methods); endpoints, tables and "
                "libraries by identity; modules and imports are places. Equal shapes aren't proof the behaviour is equal: the "
                "replay is";
  return out;
}

std::string structure_markdown(const ojson& r) {
  std::ostringstream s;
  s << "# Structure check\n\n**" << r["verdict"].get<std::string>() << "** (" << r["counted"]["before"].dump() << " before, "
    << r["counted"]["after"].dump() << " after).\n";
  auto list = [&](const char* title, const ojson& xs, auto line) {
    if (xs.empty()) return;
    s << "\n## " << title << "\n\n";
    for (const auto& x : xs) s << "- " << line(x) << "\n";
  };
  list("Outside the code, no longer reached", r["outside_no_longer_reached"], [](const ojson& x) { return "`" + x.get<std::string>() + "`"; });
  list("Outside the code, newly reached", r["outside_newly_reached"], [](const ojson& x) { return "`" + x.get<std::string>() + "`"; });
  list("Renamed", r["renamed"], [](const ojson& x) { return "`" + x["before"].get<std::string>() + "` → `" + x["after"].get<std::string>() + "`"; });
  list("Moved", r["moved"], [](const ojson& x) { return "`" + x["what"].get<std::string>() + "`: " + x["from"].get<std::string>() + " → " + x["to"].get<std::string>(); });
  list("Only before (changed or removed)", r["only_before"], [](const ojson& x) { return "`" + x["id"].get<std::string>() + "` " + x.value("at", ""); });
  list("Only after (changed or added)", r["only_after"], [](const ojson& x) { return "`" + x["id"].get<std::string>() + "` " + x.value("at", ""); });
  return s.str();
}

}  // namespace optum
