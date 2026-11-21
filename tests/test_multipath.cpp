// Multi-path edges (docs/ir.md, "also_via"): an edge found by more than one rule records the
// others next to its primary `via`, and merging an edge twice keeps every rule.
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>

#include "optum/frontends/c.hpp"
#include "optum/frontends/js.hpp"
#include "optum/frontends/python.hpp"

using namespace optum;
namespace fs = std::filesystem;

namespace {

struct Dir {
  fs::path root = fs::temp_directory_path() / ("optum_multipath_" + std::to_string(getpid()));
  Dir() {
    fs::remove_all(root);
    fs::create_directories(root);
  }
  ~Dir() { fs::remove_all(root); }
  void write(const std::string& rel, const std::string& text) const {
    fs::create_directories((root / rel).parent_path());
    std::ofstream(root / rel) << text;
  }
};

const Edge* call(const Graph& g, const std::string& from, const std::string& to) {
  for (const Edge& e : g.edges()) {
    if (e.kind == EdgeKind::Calls && g.node(e.from).id == from && g.node(e.to).id == to) return &e;
  }
  return nullptr;
}

nlohmann::json also(const Edge& e) { return e.attrs.value("also_via", nlohmann::json::array()); }

Node fn(const std::string& id) {
  Node n;
  n.id = id;
  n.kind = NodeKind::Function;
  return n;
}

}  // namespace

TEST_CASE("multipath: merging an edge twice unions its rules and keeps the later via as primary") {
  Graph g;
  g.add_node(fn("a"));
  g.add_node(fn("b"));
  auto add = [&](nlohmann::json attrs) {
    Edge e;
    e.from = 0;
    e.to = 1;
    e.kind = EdgeKind::Calls;
    e.attrs = std::move(attrs);
    g.add_edge(std::move(e));
  };
  add({{"via", "local_type"}, {"also_via", {"unique_method_name"}}});
  REQUIRE(g.edges()[0].attrs["also_via"] == nlohmann::json::array({"unique_method_name"}));

  add({{"via", "override"}, {"also_via", {"callback", "unique_method_name"}}});
  REQUIRE(g.edges().size() == 1);
  const Edge& e = g.edges()[0];
  CHECK(e.attrs["via"] == "override");  // later wins, as for any attr: the primary is unchanged
  // sorted, no duplicates, no primary; the replaced via is kept
  CHECK(e.attrs["also_via"] == nlohmann::json::array({"callback", "local_type", "unique_method_name"}));

  add({{"via", "local_type"}});  // an old primary coming back moves from also_via to via
  CHECK(g.edges()[0].attrs["via"] == "local_type");
  CHECK(g.edges()[0].attrs["also_via"] == nlohmann::json::array({"callback", "override", "unique_method_name"}));

  add(nlohmann::json::object());  // no via: nothing replaced, nothing lost
  CHECK(g.edges()[0].attrs["via"] == "local_type");
  CHECK(g.edges()[0].attrs["also_via"] == nlohmann::json::array({"callback", "override", "unique_method_name"}));
}

TEST_CASE("multipath: a single rule leaves no also_via") {
  Graph g;
  g.add_node(fn("a"));
  g.add_node(fn("b"));
  for (int i = 0; i < 2; ++i) {
    Edge e;
    e.from = 0;
    e.to = 1;
    e.kind = EdgeKind::Calls;
    e.attrs = {{"via", "local_type"}};
    g.add_edge(std::move(e));
  }
  CHECK_FALSE(g.edges()[0].attrs.contains("also_via"));
}

TEST_CASE("multipath: python records the rules that also resolve an edge") {
  Dir d;
  d.write("m.py",
          "class Widget:\n"
          "    def zap_unique(self):\n"
          "        pass\n"
          "    def other(self):\n"
          "        self.zap_unique()\n"
          "\n"
          "def typed():\n"
          "    w = Widget()\n"
          "    w.zap_unique()\n"
          "\n"
          "def chained():\n"
          "    Widget().zap_unique()\n"
          "\n"
          "def guessed(x):\n"
          "    x.zap_unique()\n");
  const Graph g = extract_python(d.root);
  const Edge* typed = call(g, "py:m.typed", "py:m.Widget.zap_unique");
  REQUIRE(typed);
  CHECK(typed->attrs["via"] == "local_type");
  CHECK(also(*typed) == nlohmann::json::array({"unique_method_name"}));

  const Edge* chained = call(g, "py:m.chained", "py:m.Widget.zap_unique");
  REQUIRE(chained);
  CHECK(chained->confidence == Confidence::Exact);
  CHECK(also(*chained) == nlohmann::json::array({"local_type", "unique_method_name"}));

  const Edge* self = call(g, "py:m.Widget.other", "py:m.Widget.zap_unique");
  REQUIRE(self);
  CHECK(also(*self) == nlohmann::json::array({"unique_method_name"}));

  const Edge* guessed = call(g, "py:m.guessed", "py:m.Widget.zap_unique");
  REQUIRE(guessed);  // one rule alone: nothing to record
  CHECK(guessed->attrs["via"] == "unique_method_name");
  CHECK_FALSE(guessed->attrs.contains("also_via"));
}

TEST_CASE("multipath: python records no extra targets") {
  Dir d;
  d.write("m.py",
          "class A:\n"
          "    def run_it(self):\n"
          "        pass\n"
          "class B:\n"
          "    def run_it(self):\n"
          "        pass\n"
          "def f():\n"
          "    a = A()\n"
          "    a.run_it()\n");
  const Graph g = extract_python(d.root);
  REQUIRE(call(g, "py:m.f", "py:m.A.run_it"));
  CHECK_FALSE(call(g, "py:m.f", "py:m.B.run_it"));  // not unique, so not a rule here either
  CHECK_FALSE(call(g, "py:m.f", "py:m.A.run_it")->attrs.contains("also_via"));
}

TEST_CASE("multipath: js records the rules that also resolve an edge") {
  Dir d;
  d.write("m.js",
          "class Widget {\n"
          "  zapUnique() {}\n"
          "  other() { this.zapUnique(); }\n"
          "}\n"
          "function typed() { const w = new Widget(); w.zapUnique(); }\n"
          "function chained() { new Widget().zapUnique(); }\n"
          "function guessed(x) { x.zapUnique(); }\n");
  const Graph g = extract_js_files(d.root, {"m.js"});
  const Edge* typed = call(g, "js:m.js#typed", "js:m.js#Widget.zapUnique");
  REQUIRE(typed);
  CHECK(typed->attrs["via"] == "local_type");
  CHECK(also(*typed) == nlohmann::json::array({"unique_method_name"}));

  const Edge* chained = call(g, "js:m.js#chained", "js:m.js#Widget.zapUnique");
  REQUIRE(chained);
  CHECK(chained->confidence == Confidence::Exact);
  CHECK(also(*chained) == nlohmann::json::array({"local_type", "unique_method_name"}));

  const Edge* self = call(g, "js:m.js#Widget.other", "js:m.js#Widget.zapUnique");
  REQUIRE(self);
  CHECK(also(*self) == nlohmann::json::array({"unique_method_name"}));

  const Edge* guessed = call(g, "js:m.js#guessed", "js:m.js#Widget.zapUnique");
  REQUIRE(guessed);
  CHECK_FALSE(guessed->attrs.contains("also_via"));
}

TEST_CASE("multipath: c records a macro of the same name as a second way to the function") {
  Dir d;
  d.write("a.c",
          "int helper(int x) { return x; }\n"
          "int plain(int x) { return x; }\n"
          "#define helper(x) helper(x)\n"
          "int run(void) { return helper(1) + plain(2); }\n");
  const Graph g = extract_c_files(d.root, {"a.c"});
  const Edge* helper = call(g, "c:a.c#run", "c:a.c#helper");
  REQUIRE(helper);
  CHECK(also(*helper) == nlohmann::json::array({"macro"}));
  const Edge* plain = call(g, "c:a.c#run", "c:a.c#plain");
  REQUIRE(plain);
  CHECK_FALSE(plain->attrs.contains("also_via"));
}
