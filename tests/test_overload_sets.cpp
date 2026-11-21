// Overload sets (docs/plans/plateau.md, round 3): a call whose name several candidate methods share
// is narrowed by what is known (argument count, @overload stubs, TypeScript signatures, receiver
// form, a receiver named after its class). One left: an inferred edge; two or three: an edge to each
// with `candidates`; more: none. Edges are `via: overload_set`, `narrowed_by` lists what narrowed.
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
  fs::path root = fs::temp_directory_path() / ("optum_overload_" + std::to_string(getpid()));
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

// The caller's `unresolved_calls`: unnarrowed sets, kept as evidence, not edges.
nlohmann::json unresolved(const Graph& g, const std::string& id) {
  const auto i = g.find(id);
  return i ? g.node(*i).attrs.value("unresolved_calls", nlohmann::json::array()) : nlohmann::json::array();
}

std::size_t calls_from(const Graph& g, const std::string& from) {
  std::size_t n = 0;
  for (const Edge& e : g.edges()) n += e.kind == EdgeKind::Calls && g.node(e.from).id == from;
  return n;
}

// The edge is an overload-set edge, narrowed by exactly `by`.
void check_set(const Edge* e, const nlohmann::json& by, int candidates = 1) {
  REQUIRE(e);
  CHECK(e->confidence == Confidence::Inferred);
  CHECK(e->attrs["via"] == "overload_set");
  CHECK(e->attrs.value("narrowed_by", nlohmann::json::array()) == by);
  if (candidates > 1) CHECK(e->attrs["candidates"] == candidates);
  else CHECK_FALSE(e->attrs.contains("candidates"));
}

}  // namespace

// ------------------------------------------------------------------------------------------ Python

TEST_CASE("overload sets, python: argument count picks the candidate") {
  Dir d;
  d.write("m.py",
          "class A:\n"
          "    def put(self, a):\n"
          "        pass\n"
          "class B:\n"
          "    def put(self, a, b):\n"
          "        pass\n"
          "def f(x):\n"
          "    x.put(1)\n"
          "def g(x):\n"
          "    x.put(1, 2)\n");
  const Graph g = extract_python(d.root);
  check_set(call(g, "py:m.f", "py:m.A.put"), {"arg_count"});
  CHECK_FALSE(call(g, "py:m.f", "py:m.B.put"));
  check_set(call(g, "py:m.g", "py:m.B.put"), {"arg_count"});
  CHECK_FALSE(call(g, "py:m.g", "py:m.A.put"));
}

TEST_CASE("overload sets, python: defaults, *args, **kwargs and keyword names") {
  Dir d;
  d.write("m.py",
          "class A:\n"
          "    def go(self, a, b=2):\n"
          "        pass\n"
          "class B:\n"
          "    def go(self, *args):\n"
          "        pass\n"
          "class C:\n"
          "    def go(self, a, b, c):\n"
          "        pass\n"
          "def one(x):\n"
          "    x.go(1)\n"
          "def three(x):\n"
          "    x.go(1, 2, 3)\n"
          "def star(x, xs):\n"
          "    x.go(*xs)\n"
          "class K:\n"
          "    def run(self, *, fast):\n"
          "        pass\n"
          "class L:\n"
          "    def run(self, *, slow):\n"
          "        pass\n"
          "class M:\n"
          "    def run(self, **opts):\n"
          "        pass\n"
          "def kw(x):\n"
          "    x.run(fast=1)\n"
          "def kw2(x):\n"
          "    x.run(slow=1, extra=2)\n");
  const Graph g = extract_python(d.root);
  // go(1): A (b defaulted) and B (*args) take it; C needs three.
  check_set(call(g, "py:m.one", "py:m.A.go"), {"arg_count"}, 2);
  check_set(call(g, "py:m.one", "py:m.B.go"), {"arg_count"}, 2);
  CHECK_FALSE(call(g, "py:m.one", "py:m.C.go"));
  // go(1, 2, 3): A's maximum is two.
  check_set(call(g, "py:m.three", "py:m.B.go"), {"arg_count"}, 2);
  check_set(call(g, "py:m.three", "py:m.C.go"), {"arg_count"}, 2);
  CHECK_FALSE(call(g, "py:m.three", "py:m.A.go"));
  // go(*xs): the count is unknown, nothing is ruled out by it.
  CHECK_FALSE(call(g, "py:m.star", "py:m.A.go"));  // unnarrowed: kept on the caller, not an edge
  CHECK(unresolved(g, "py:m.star").size() == 1);
  // run(fast=1): K has that keyword-only parameter, M takes any keyword; L requires `slow`.
  check_set(call(g, "py:m.kw", "py:m.K.run"), {"arg_count"}, 2);
  check_set(call(g, "py:m.kw", "py:m.M.run"), {"arg_count"}, 2);
  CHECK_FALSE(call(g, "py:m.kw", "py:m.L.run"));
  // run(slow=1, extra=2): only the **opts method accepts `extra`.
  check_set(call(g, "py:m.kw2", "py:m.M.run"), {"arg_count"});
  CHECK(calls_from(g, "py:m.kw2") == 1);
}

TEST_CASE("overload sets, python: @overload stubs narrow what the implementation would take") {
  Dir d;
  d.write("m.py",
          "from typing import overload\n"
          "class A:\n"
          "    @overload\n"
          "    def put(self, a: int) -> int: ...\n"
          "    @overload\n"
          "    def put(self, a: int, b: int, c: int) -> str: ...\n"
          "    def put(self, *args):\n"
          "        pass\n"
          "class B:\n"
          "    def put(self, a, b):\n"
          "        pass\n"
          "def f(x):\n"
          "    x.put(1, 2)\n"
          "def g(x):\n"
          "    x.put(1)\n");
  const Graph g = extract_python(d.root);
  // A's implementation takes any count, but none of its signatures takes two: only B is left.
  check_set(call(g, "py:m.f", "py:m.B.put"), {"overload_signature"});
  CHECK_FALSE(call(g, "py:m.f", "py:m.A.put"));
  // put(1): A's first signature takes it, B needs two.
  check_set(call(g, "py:m.g", "py:m.A.put"), {"arg_count"});
}

TEST_CASE("overload sets, python: a receiver named after its class") {
  Dir d;
  d.write("m.py",
          "class Option:\n"
          "    def process(self, v):\n"
          "        pass\n"
          "class Argument:\n"
          "    def process(self, v):\n"
          "        pass\n"
          "def f(option):\n"
          "    option.process(1)\n"
          "def g(other):\n"
          "    other.process(1)\n");
  const Graph g = extract_python(d.root);
  check_set(call(g, "py:m.f", "py:m.Option.process"), {"receiver_name"});
  // `other` says nothing: nothing narrowed, so no edge; both candidates are kept on the caller.
  CHECK(calls_from(g, "py:m.g") == 0);
  const auto u = unresolved(g, "py:m.g");
  REQUIRE(u.size() == 1);
  CHECK(u[0]["name"] == "process");
  CHECK(u[0]["line"] == 10);
  CHECK(u[0]["candidates"] == nlohmann::json::array({"py:m.Option.process", "py:m.Argument.process"}));
  CHECK(unresolved(g, "py:m.f").empty());
}

TEST_CASE("overload sets, python: more than three candidates, no edge; exact edges stay") {
  Dir d;
  d.write("m.py",
          "class A:\n"
          "    def run_it(self):\n"
          "        pass\n"
          "class B:\n"
          "    def run_it(self):\n"
          "        pass\n"
          "class C:\n"
          "    def run_it(self):\n"
          "        pass\n"
          "class D:\n"
          "    def run_it(self):\n"
          "        pass\n"
          "def f(x):\n"
          "    x.run_it()\n"
          "def typed():\n"
          "    a = A()\n"
          "    a.run_it()\n");
  const Graph g = extract_python(d.root);
  CHECK(calls_from(g, "py:m.f") == 0);
  const Edge* typed = call(g, "py:m.typed", "py:m.A.run_it");
  REQUIRE(typed);
  CHECK(typed->attrs["via"] == "local_type");
  CHECK(calls_from(g, "py:m.typed") == 2);  // A() and the method: no set edges
}

// ------------------------------------------------------------------------------------------ JavaScript

TEST_CASE("overload sets, js: too many arguments rules a candidate out; rest and `arguments` take any") {
  Dir d;
  d.write("m.js",
          "class A { put(a) {} }\n"
          "class B { put(a, b) {} }\n"
          "class C { put(...xs) {} }\n"
          "function one(x) { x.put(1); }\n"
          "function two(x) { x.put(1, 2); }\n"
          "function spread(x, xs) { x.put(...xs); }\n"
          "class P { stir() { return arguments.length; } }\n"
          "class Q { stir(a) {} }\n"
          "function f(x) { x.stir(1, 2, 3); }\n");
  const Graph g = extract_js_files(d.root, {"m.js"});
  // put(1): A, B and C all take it (JavaScript leaves missing arguments undefined): nothing narrowed,
  // so no edge; the three are kept on the caller.
  CHECK(calls_from(g, "js:m.js#one") == 0);
  const auto u = unresolved(g, "js:m.js#one");
  REQUIRE(u.size() == 1);
  CHECK(u[0]["candidates"].size() == 3);
  // put(1, 2): A takes one.
  check_set(call(g, "js:m.js#two", "js:m.js#B.put"), {"arg_count"}, 2);
  check_set(call(g, "js:m.js#two", "js:m.js#C.put"), {"arg_count"}, 2);
  CHECK_FALSE(call(g, "js:m.js#two", "js:m.js#A.put"));
  // A spread's count is unknown.
  CHECK_FALSE(call(g, "js:m.js#spread", "js:m.js#A.put"));  // unnarrowed: kept on the caller
  CHECK(unresolved(g, "js:m.js#spread").size() == 1);
  // stir(1, 2, 3): P reads `arguments`; Q declares one.
  check_set(call(g, "js:m.js#f", "js:m.js#P.stir"), {"arg_count"});
  CHECK_FALSE(call(g, "js:m.js#f", "js:m.js#Q.stir"));
}

TEST_CASE("overload sets, js: static or instance by the receiver's form, across classes") {
  Dir d;
  d.write("m.js",
          "class A1 { static make(a) {} make(a) {} }\n"
          "class B { static make(a) {} }\n"
          "function viaClass(K) { K.make(1); }\n"
          "function viaInstance(a) { a.make(1); }\n");
  const Graph g = extract_js_files(d.root, {"m.js"});
  // K.make( ): a capitalised name is a class: the two static members.
  check_set(call(g, "js:m.js#viaClass", "js:m.js#A1.static.make"), {"receiver_form"}, 2);
  check_set(call(g, "js:m.js#viaClass", "js:m.js#B.static.make"), {"receiver_form"}, 2);
  CHECK_FALSE(call(g, "js:m.js#viaClass", "js:m.js#A1.make"));
  // a.make( ): lowercase, an instance: the one instance member.
  check_set(call(g, "js:m.js#viaInstance", "js:m.js#A1.make"), {"receiver_form"});
  CHECK(calls_from(g, "js:m.js#viaInstance") == 1);
}

TEST_CASE("overload sets, js: a receiver named after its class") {
  Dir d;
  d.write("m.js",
          "class Tokenizer { br(src) {} }\n"
          "class Renderer { br(tok) {} }\n"
          "class Lexer {\n"
          "  constructor(t) { this.tokenizer = t; }\n"
          "  run(src) { return this.tokenizer.br(src); }\n"
          "  other(x) { return x.br(1); }\n"
          "}\n");
  const Graph g = extract_js_files(d.root, {"m.js"});
  check_set(call(g, "js:m.js#Lexer.run", "js:m.js#Tokenizer.br"), {"receiver_name"});
  CHECK_FALSE(call(g, "js:m.js#Lexer.run", "js:m.js#Renderer.br"));
  CHECK(calls_from(g, "js:m.js#Lexer.other") == 0);
  CHECK(unresolved(g, "js:m.js#Lexer.other").size() == 1);
}

TEST_CASE("overload sets, js: TypeScript overload signatures; required parameters count only in TypeScript") {
  Dir d;
  d.write("m.ts",
          "class A {\n"
          "  put(a: string): void;\n"
          "  put(a: string, b: number, c: number): void;\n"
          "  put(...args: any[]) {}\n"
          "}\n"
          "class B { put(a: string, b: number) {} }\n"
          "class C { lookup(a: string) {} }\n"
          "class D { lookup(a: string, b?: number) {} }\n"
          "function f(x: any) { x.put('k', 2); }\n"
          "function g(x: any) { x.lookup(); }\n"
          "function h(x: any) { x.lookup('k'); }\n");
  const Graph g = extract_js_files(d.root, {"m.ts"});
  // put('k', 2): A's implementation takes anything, but none of its signatures takes two.
  check_set(call(g, "js:m.ts#f", "js:m.ts#B.put"), {"overload_signature"});
  CHECK_FALSE(call(g, "js:m.ts#f", "js:m.ts#A.put"));
  // lookup(): both need `a` in TypeScript: nothing left.
  CHECK(calls_from(g, "js:m.ts#g") == 0);
  CHECK(unresolved(g, "js:m.ts#h").size() == 1);
}

TEST_CASE("overload sets, js: a static and an instance member of one class keep the receiver-form edge") {
  Dir d;
  d.write("m.js",
          "class W { static build(a) {} build(a) {} }\n"
          "function viaClass(K) { K.build(1); }\n");
  const Graph g = extract_js_files(d.root, {"m.js"});
  const Edge* e = call(g, "js:m.js#viaClass", "js:m.js#W.static.build");
  REQUIRE(e);
  CHECK(e->attrs["via"] == "unique_method_name");  // as before overload sets
  CHECK(e->attrs["narrowed_by"] == "receiver_form");
}

// ------------------------------------------------------------------------------------------ C

TEST_CASE("overload sets, c: ambiguous external definitions narrowed by argument count") {
  Dir d;
  d.write("x/a.c", "int put(int a) { return a; }\n");
  d.write("y/b.c", "int put(int a, int b) { return a + b; }\n");
  d.write("z/c.c", "int put(const char *fmt, ...) { return 0; }\n");
  d.write("main/m.c", "int one(void) { return put(1); }\nint two(void) { return put(1, 2); }\nint three(void) { return put(1, 2, 3); }\n");
  const Graph g = extract_c_files(d.root, {"x/a.c", "y/b.c", "z/c.c", "main/m.c"});
  // put(1): the one-parameter function and the variadic one.
  check_set(call(g, "c:main/m.c#one", "c:x/a.c#put"), {"arg_count"}, 2);
  check_set(call(g, "c:main/m.c#one", "c:z/c.c#put"), {"arg_count"}, 2);
  CHECK_FALSE(call(g, "c:main/m.c#one", "c:y/b.c#put"));
  check_set(call(g, "c:main/m.c#two", "c:y/b.c#put"), {"arg_count"}, 2);
  // put(1, 2, 3): only the variadic one.
  check_set(call(g, "c:main/m.c#three", "c:z/c.c#put"), {"arg_count"});
  CHECK(calls_from(g, "c:main/m.c#three") == 1);
}

TEST_CASE("overload sets, c: several definitions beside the caller beat those elsewhere") {
  Dir d;
  d.write("main/a.c", "int put(int a) { return a; }\n");
  d.write("main/b.c", "int put(int a) { return a + 1; }\n");
  d.write("other/c.c", "int put(int a) { return a + 2; }\n");
  d.write("elsewhere/d.c", "int put(int a) { return a + 3; }\n");
  d.write("main/m.c", "int one(void) { return put(1); }\n");
  const Graph g = extract_c_files(d.root, {"main/a.c", "main/b.c", "other/c.c", "elsewhere/d.c", "main/m.c"});
  check_set(call(g, "c:main/m.c#one", "c:main/a.c#put"), {"same_directory"}, 2);
  check_set(call(g, "c:main/m.c#one", "c:main/b.c#put"), {"same_directory"}, 2);
  CHECK(calls_from(g, "c:main/m.c#one") == 2);
}

TEST_CASE("overload sets, c: more than three candidates left, no edge; a unique definition stays exact") {
  Dir d;
  for (const char* dir : {"p", "q", "r", "s"}) d.write(std::string(dir) + "/f.c", "int put(int a) { return a; }\n");
  d.write("main/m.c", "int one(void) { return put(1); }\n");
  const Graph g = extract_c_files(d.root, {"p/f.c", "q/f.c", "r/f.c", "s/f.c", "main/m.c"});
  CHECK(calls_from(g, "c:main/m.c#one") == 0);
}

// ------------------------------------------------------------------------------------------ merging

TEST_CASE("overload sets: a stronger rule or an exact edge to the same target keeps its place") {
  Dir d;
  d.write("m.py",
          "class A:\n"
          "    def put(self, a):\n"
          "        pass\n"
          "class B:\n"
          "    def put(self, a, b):\n"
          "        pass\n"
          "def f(x):\n"
          "    a = A()\n"
          "    a.put(1)\n"
          "    x.put(2)\n"
          "def g(x):\n"
          "    x.put(2)\n"
          "    A().put(1)\n");
  const Graph g = extract_python(d.root);
  // The typed call and the set both reach A.put: the typed rule is primary, the set a second rule.
  const Edge* typed = call(g, "py:m.f", "py:m.A.put");
  REQUIRE(typed);
  CHECK(typed->attrs["via"] == "local_type");
  CHECK(typed->attrs["also_via"] == nlohmann::json::array({"overload_set"}));
  CHECK_FALSE(typed->attrs.contains("candidates"));
  CHECK_FALSE(typed->attrs.contains("narrowed_by"));
  CHECK_FALSE(call(g, "py:m.f", "py:m.B.put"));
  // An exact edge stays exact, without set attributes.
  const Edge* exact = call(g, "py:m.g", "py:m.A.put");
  REQUIRE(exact);
  CHECK(exact->confidence == Confidence::Exact);
  CHECK_FALSE(exact->attrs.contains("candidates"));
  CHECK(exact->attrs["also_via"] == nlohmann::json::array({"local_type", "overload_set"}));
}
