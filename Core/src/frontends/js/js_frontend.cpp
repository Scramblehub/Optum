// JavaScript / TypeScript frontend. Rules: docs/frontends.md ("JavaScript and TypeScript").
//
// Same shape as the Python frontend: pass 1 (parallel, per file) reduces each syntax tree to a
// compact ModuleInfo; pass 2 (parallel, per module) resolves calls and imports. JS specifics:
// modules are files; exports are explicit (ES `export`, CommonJS `module.exports`); `this` is
// lexical in arrow functions only; anonymous callbacks are scopes of their own whose calls count
// for the enclosing named function; TypeScript annotations give types to parameters and fields.

#include "optum/frontends/js.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <regex>
#include <unordered_map>
#include <unordered_set>

#include "../../ts_util.hpp"
#include "../common.hpp"
#include "../names.hpp"
#include "../../test_code.hpp"
#include "optum/http.hpp"
#include "optum/sql.hpp"

extern "C" const TSLanguage* tree_sitter_javascript();
extern "C" const TSLanguage* tree_sitter_typescript();
extern "C" const TSLanguage* tree_sitter_tsx();

namespace optum {
namespace {

namespace fs = std::filesystem;
using frontends::parallel_for;
using frontends::http_external_node;
using frontends::read_file;
using frontends::sql_store_node;
using frontends::to_upper;

// ===================================================================== pass 1 data

struct Expr {
  enum class Kind : std::uint8_t { Other, Name, Member, Call, New, Str, This, Super, TypeRef, Require, RequirePattern, Object,
                                   Concat };
  Kind kind = Kind::Other;
  std::string text;       // Name: identifier. Member: property. Require: the module specifier.
  std::vector<Expr> sub;  // Member: {object}. Call: {function}. New: {constructor}. TypeRef: {type}.
  // Str, RequirePattern: literal pieces and holes (identifier or ""). Object: its keys, as (false, key).
  std::vector<std::pair<bool, std::string>> parts;
};

enum class DefKind : std::uint8_t { Module, Class, Function };

struct Binding {
  bool ns = false;    // true: the whole module (import * as x, const x = require(...))
  std::string spec;   // module specifier as written
  std::string name;   // otherwise: the exported name ("default" for default imports)
};

// How many arguments a function takes: `required` leading ones, up to `max` (-1: a rest parameter
// or `arguments`).
struct Sig {
  int required = 0;
  int max = 0;
};

struct Def {
  std::string name, qual;
  DefKind kind = DefKind::Module;
  int parent = -1;
  bool arrow = false;      // arrow functions see the outer `this`
  bool anonymous = false;  // callbacks: a scope, but not a node
  std::string accessor;    // "get" / "set" for getters and setters
  bool is_static = false;  // class members declared `static`: id Class.static.name, kept apart from instance members
  std::string inner_name;  // classes: `var A = class _A {}` binds _A inside the body
  std::uint32_t line = 1, end_line = 1;
  std::optional<Expr> base;  // classes: extends
  std::unordered_map<std::string, int> children;
  std::unordered_map<std::string, Binding> bindings;
  std::unordered_set<std::string> locals;
  std::unordered_map<std::string, Expr> values;  // last simple value, or a TypeRef from an annotation
  // Classes: values (or TypeRefs) of this.<attr>, with the scope to resolve them in.
  std::unordered_map<std::string, std::vector<std::pair<int, Expr>>> attr_values;
  std::vector<Expr> returns;  // functions: returned expressions that name something (first few)
  Sig sig;                    // functions: the parameter list
  // Classes (TypeScript): the overload signatures declared above a method, by member key.
  std::unordered_map<std::string, std::vector<Sig>> overloads;
};

struct Export {
  enum class Kind : std::uint8_t { Local, Reexport, Namespace };
  Kind kind = Kind::Local;
  std::string name;  // Local: name in module scope. Reexport: name in the other module.
  std::string spec;  // Reexport / Namespace
};

struct ImportRef {
  std::string spec;
  std::uint32_t line = 0;
};

struct CallSite {
  int scope = 0;  // where names resolve (may be an anonymous callback)
  int attr = 0;   // who the call counts for: the nearest named function, or the module
  Expr callee;
  bool is_new = false;
  std::optional<Expr> first_arg;
  std::string method_option;  // fetch(url, { method: "POST" })
  std::vector<Expr> callbacks;  // arguments naming a function (a name or member), for callbacks
  int nargs = 0;
  bool shape_known = false;  // arguments read from source
  bool spread = false;       // f(...xs): the count is unknown
  std::optional<Expr> body;        // a request body, axios-style: axios.post(url, body)
  std::optional<Expr> fetch_body;  // fetch-style: fetch(url, { body: JSON.stringify(x) })
  std::uint32_t line = 0;
};

struct ModuleInfo {
  std::string path;  // relative to the root, '/' separated
  std::size_t lines = 0;
  bool syntax_error = false;
  bool unreadable = false;
  std::vector<Def> defs;  // defs[0] is the module
  std::vector<ImportRef> imports;
  std::vector<CallSite> calls;
  std::unordered_map<std::string, Export> exports;
  std::vector<std::string> star_exports;
  frontends::NameUses names;  // name uses outside definitions
  bool test_file = false;
};

// ===================================================================== pass 1

class Summarizer {
 public:
  Summarizer(ModuleInfo& m, std::string_view src)
      : m_(m), src_(src),
        typescript_(m.path.ends_with(".ts") || m.path.ends_with(".tsx") || m.path.ends_with(".mts") || m.path.ends_with(".cts")) {}

  void run(TSNode root) {
    Def mod;
    mod.end_line = ts::end_line(root);
    m_.defs.push_back(std::move(mod));
    walk_children(root, 0, 0);
  }

 private:
  ModuleInfo& m_;
  std::string_view src_;
  bool typescript_ = false;
  int depth_ = 0;  // recursion depth of walk()

  std::string text(TSNode n) const { return std::string(ts::text(n, src_)); }
  Def& def(int i) { return m_.defs[static_cast<std::size_t>(i)]; }

  void walk_children(TSNode n, int s, int a) {
    ts::for_named(n, [&](TSNode c) { walk(c, s, a); });
  }

  // s: the scope new definitions and locals belong to. a: who calls count for.
  void walk(TSNode n, int s, int a) {
    const frontends::DepthGuard guard(depth_);
    if (guard.too_deep()) return;
    const std::string_view t = ts_node_type(n);
    if (t == "function_declaration" || t == "generator_function_declaration") {
      return on_function(n, text(ts::field(n, "name")), s, false);
    }
    if (t == "class_declaration" || t == "abstract_class_declaration") return on_class(n, text(ts::field(n, "name")), s, a);
    if (t == "method_definition") return on_method(n, s);
    if (t == "method_signature" && def(s).kind == DefKind::Class) return on_method_signature(n, s);
    if (t == "public_field_definition" || t == "field_definition") return on_field(n, s, a);
    if (t == "variable_declarator") return on_declarator(n, s, a);
    if (t == "arrow_function" || t == "function_expression" || t == "function" || t == "generator_function") {
      return on_anonymous(n, s, a);
    }
    if (t == "import_statement") return on_import(n);
    if (t == "export_statement") return on_export(n, s, a);
    if (t == "assignment_expression") return on_assignment(n, s, a);
    if (t == "return_statement" && def(s).kind == DefKind::Function && def(s).returns.size() < 4 &&
        ts_node_named_child_count(n) == 1) {
      Expr r = to_expr(ts_node_named_child(n, 0));
      if (r.kind != Expr::Kind::Other && r.kind != Expr::Kind::Str) def(s).returns.push_back(std::move(r));
    }
    if (t == "call_expression") on_call(n, s, a, false);
    else if (t == "new_expression") on_call(n, s, a, true);
    else if (t == "for_in_statement") bind_names(ts::field(n, "left"), s, nullptr);
    else if (t == "catch_clause") bind_names(ts::field(n, "parameter"), s, nullptr);
    walk_children(n, s, a);
  }

  // Static members are keyed "static:name" in `children`, apart from instance members. Their id is
  // always Class.static.name, so it doesn't change when an instance member of that name is added.
  static std::string member_key(const std::string& name, bool is_static) { return is_static ? "static:" + name : name; }

  int add_def(TSNode n, std::string name, DefKind kind, int parent, bool arrow, bool anonymous = false,
              bool is_static = false) {
    const std::string key = member_key(name, is_static);
    if (!anonymous) {
      if (auto it = def(parent).children.find(key); it != def(parent).children.end()) return it->second;
    }
    Def d;
    // Names are qualified by the nearest named ancestor: callbacks don't appear in ids.
    int named = parent;
    while (named > 0 && def(named).anonymous) named = def(named).parent;
    const std::string& pq = def(named).qual;
    d.qual = anonymous ? pq : pq.empty() ? name : pq + (is_static ? ".static." : ".") + name;
    d.is_static = is_static;
    d.name = std::move(name);
    d.kind = kind;
    d.parent = parent;
    d.arrow = arrow;
    d.anonymous = anonymous;
    d.line = ts::line(n);
    d.end_line = ts::end_line(n);
    const int idx = static_cast<int>(m_.defs.size());
    if (!anonymous) def(parent).children.emplace(key, idx);
    m_.defs.push_back(std::move(d));
    return idx;
  }

  // The scope a new named def or local should be visible from: callbacks are scopes too.
  int named_attr(int s) {
    while (s > 0 && def(s).anonymous) s = def(s).parent;
    return s;
  }

  // The parameter list's arity. A body that reads `arguments` takes any number.
  Sig signature(TSNode params, TSNode body) const {
    Sig sig;
    if (ts_node_is_null(params)) return sig;
    if (ts::is(params, "identifier")) {
      sig.required = sig.max = 1;
      return sig;
    }
    bool optional_seen = false;
    ts::for_named(params, [&](TSNode p) {
      const std::string_view pt = ts_node_type(p);
      if (pt == "comment") return;
      bool rest = pt == "rest_pattern";
      bool optional = pt == "assignment_pattern" || pt == "optional_parameter";
      if (pt == "required_parameter") {
        TSNode pat = ts::field(p, "pattern");
        if (ts_node_is_null(pat)) pat = ts::field(p, "name");
        if (ts::is(pat, "this")) return;  // TypeScript's `this: T` is not an argument
        rest = ts::is(pat, "rest_pattern");
        optional = !ts_node_is_null(ts::field(p, "value"));
      } else if (pt == "optional_parameter") {
        TSNode pat = ts::field(p, "pattern");
        if (ts_node_is_null(pat)) pat = ts::field(p, "name");
        if (ts::is(pat, "this")) return;
      }
      if (rest) {
        sig.max = -1;
        return;
      }
      optional_seen = optional_seen || optional;
      if (sig.max >= 0) ++sig.max;
      if (!optional_seen) ++sig.required;
    });
    // JavaScript fills missing arguments with undefined and getter/setter methods are written
    // `name(v) { if (v === undefined) return this._name; ... }`: too few says nothing there. In
    // TypeScript a missing required argument is an error.
    if (!typescript_) sig.required = 0;
    if (!ts_node_is_null(body) && src_.substr(ts_node_start_byte(body), ts_node_end_byte(body) - ts_node_start_byte(body)).find("arguments") != std::string_view::npos) {
      sig.max = -1;
    }
    return sig;
  }

  void bind_params(TSNode params, int idx, bool constructor, int cls) {
    if (ts_node_is_null(params)) return;
    if (ts::is(params, "identifier")) {  // x => ...
      def(idx).locals.insert(text(params));
      return;
    }
    ts::for_named(params, [&](TSNode p) {
      const std::string_view pt = ts_node_type(p);
      if (pt == "required_parameter" || pt == "optional_parameter") {
        TSNode pat = ts::field(p, "pattern");
        if (ts_node_is_null(pat)) pat = ts::field(p, "name");
        std::optional<Expr> type = type_ref(ts::field(p, "type"));
        bind_names(pat, idx, type ? &*type : nullptr);
        // TypeScript parameter properties: constructor(private repo: Repo) sets this.repo.
        bool property = false;
        const uint32_t count = ts_node_child_count(p);
        for (uint32_t i = 0; i < count; ++i) {
          const std::string_view ct = ts_node_type(ts_node_child(p, i));
          property = property || ct == "accessibility_modifier" || ct == "readonly";
        }
        if (constructor && property && cls >= 0 && ts::is(pat, "identifier") && type) {
          def(cls).attr_values[text(pat)].emplace_back(idx, *type);
        }
      } else if (pt == "assignment_pattern") {
        bind_names(ts::field(p, "left"), idx, nullptr);
      } else if (pt != "comment") {
        bind_names(p, idx, nullptr);
      }
    });
  }

  void on_function(TSNode n, std::string name, int s, bool arrow, int cls = -1, bool is_static = false) {
    if (name.empty()) return on_anonymous(n, s, named_attr(s));
    const int idx = add_def(n, std::move(name), DefKind::Function, s, arrow, false, is_static);
    TSNode params = ts::field(n, "parameters");
    if (ts_node_is_null(params)) params = ts::field(n, "parameter");
    bind_params(params, idx, def(idx).name == "constructor", cls);
    if (!ts_node_is_null(params)) walk(params, s, named_attr(s));  // default values
    const TSNode body = ts::field(n, "body");
    def(idx).sig = signature(params, body);
    if (!ts_node_is_null(body)) walk(body, idx, idx);
  }

  void on_anonymous(TSNode n, int s, int a) {
    const bool arrow = ts::is(n, "arrow_function");
    const int idx = add_def(n, "", DefKind::Function, s, arrow, true);
    TSNode params = ts::field(n, "parameters");
    if (ts_node_is_null(params)) params = ts::field(n, "parameter");
    bind_params(params, idx, false, -1);
    const TSNode body = ts::field(n, "body");
    if (!ts_node_is_null(body)) walk(body, idx, a);
  }

  void on_class(TSNode n, std::string name, int s, int a) {
    if (name.empty()) name = "default";
    const std::string inner = text(ts::field(n, "name"));  // class expressions: `class _A {}`
    const int idx = add_def(n, std::move(name), DefKind::Class, s, false);
    if (!inner.empty() && inner != def(idx).name) def(idx).inner_name = inner;
    ts::for_named(n, [&](TSNode c) {
      if (!ts::is(c, "class_heritage")) return;
      ts::for_named(c, [&](TSNode h) {
        if (ts::is(h, "extends_clause")) def(idx).base = to_expr(ts::field(h, "value"));  // TypeScript
        else if (!ts::is(h, "implements_clause") && !def(idx).base) def(idx).base = to_expr(h);  // JavaScript
      });
      walk(c, s, a);
    });
    const TSNode body = ts::field(n, "body");
    // Field initializers run at construction but read like class-body code: they count for `a`.
    if (!ts_node_is_null(body)) walk_children(body, idx, a);
  }

  static bool is_static_member(TSNode m) {
    TSNode name = ts::field(m, "name");
    if (ts_node_is_null(name)) name = ts::field(m, "property");
    const uint32_t count = ts_node_child_count(m);
    for (uint32_t i = 0; i < count; ++i) {
      const TSNode c = ts_node_child(m, i);
      if (ts_node_eq(c, name)) break;
      if (ts::is(c, "static")) return true;
    }
    return false;
  }

  // The member's name as used in ids. A computed key `[kX]` that is an identifier (or Symbol.x)
  // names the member by that constant, brackets kept: `[kX]`. Other computed keys: "".
  std::string member_name(TSNode m) {
    TSNode name = ts::field(m, "name");
    if (ts_node_is_null(name)) name = ts::field(m, "property");
    if (ts_node_is_null(name)) return "";
    if (ts::is(name, "computed_property_name")) {
      const TSNode inner = ts_node_named_child(name, 0);
      if (ts_node_named_child_count(name) == 1 && (ts::is(inner, "identifier") || ts::is(inner, "member_expression"))) {
        return "[" + text(inner) + "]";
      }
      return "";
    }
    std::string nm = text(name);
    if (ts::is(name, "string") && nm.size() >= 2) nm = nm.substr(1, nm.size() - 2);
    return nm;
  }

  void on_method(TSNode n, int cls) {
    const std::string nm = member_name(n);
    if (nm.empty()) return;  // other computed keys: not nodes
    // Object literal methods ({ get() {...} }) aren't nodes yet: a scope, like a callback.
    if (def(cls).kind != DefKind::Class) return on_anonymous(n, cls, named_attr(cls));
    const bool is_static = is_static_member(n);
    on_function(n, nm, cls, false, cls, is_static);
    const uint32_t count = ts_node_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
      const std::string_view ct = ts_node_type(ts_node_child(n, i));
      if (ct == "get" || ct == "set") def(def(cls).children.at(member_key(nm, is_static))).accessor = std::string(ct);
    }
  }

  // TypeScript: `m(x: string): void;` above the implementation is one of its overloads.
  void on_method_signature(TSNode n, int cls) {
    const std::string nm = member_name(n);
    if (nm.empty()) return;
    def(cls).overloads[member_key(nm, is_static_member(n))].push_back(signature(ts::field(n, "parameters"), TSNode{}));
  }

  void on_field(TSNode n, int cls, int a) {
    TSNode name = ts::field(n, "name");
    if (ts_node_is_null(name)) name = ts::field(n, "property");
    const TSNode value = ts::field(n, "value");
    if (ts_node_is_null(name) || ts::is(name, "computed_property_name")) return;
    const std::string nm = text(name);
    if (ts::is(value, "arrow_function") || ts::is(value, "function_expression")) {
      return on_function(value, nm, cls, ts::is(value, "arrow_function"), -1, is_static_member(n));
    }
    if (def(cls).kind == DefKind::Class) {
      std::optional<Expr> type = type_ref(ts::field(n, "type"));
      if (type) def(cls).attr_values[nm].emplace_back(a, *type);
      else if (!ts_node_is_null(value)) def(cls).attr_values[nm].emplace_back(a, to_expr(value));
    }
    if (!ts_node_is_null(value)) walk(value, cls, a);
  }

  // require("x") or require("x").name, as written in a declarator.
  static bool is_require(TSNode call, std::string_view src) {
    return ts::is(call, "call_expression") && ts::text(ts::field(call, "function"), src) == "require";
  }
  std::optional<std::string> string_arg(TSNode call) {
    const TSNode args = ts::field(call, "arguments");
    if (ts_node_is_null(args) || ts_node_named_child_count(args) == 0) return std::nullopt;
    const Expr e = to_expr(ts_node_named_child(args, 0));
    if (e.kind != Expr::Kind::Str) return std::nullopt;
    std::string out;
    for (const auto& [hole, piece] : e.parts) {
      if (hole) return std::nullopt;
      out += piece;
    }
    return out;
  }

  void on_declarator(TSNode n, int s, int a) {
    const TSNode name = ts::field(n, "name");
    const TSNode value = ts::field(n, "value");
    const std::string_view vt = ts_node_is_null(value) ? "" : ts_node_type(value);
    if (ts::is(name, "identifier") && (vt == "arrow_function" || vt == "function_expression" || vt == "function" ||
                                       vt == "generator_function")) {
      return on_function(value, text(name), s, vt == "arrow_function");
    }
    if (ts::is(name, "identifier") && vt == "class") return on_class(value, text(name), s, a);

    // CommonJS imports.
    TSNode req = value;
    std::string member;
    if (vt == "member_expression" && is_require(ts::field(value, "object"), src_)) {
      req = ts::field(value, "object");
      member = text(ts::field(value, "property"));
    }
    if (is_require(req, src_)) {
      if (auto spec = string_arg(req)) {
        m_.imports.push_back({*spec, ts::line(n)});
        auto bind = [&](const std::string& local, Binding b) {
          def(s).bindings[local] = std::move(b);
          def(s).locals.erase(local);
        };
        if (ts::is(name, "identifier")) {
          bind(text(name), member.empty() ? Binding{true, *spec, ""} : Binding{false, *spec, member});
        } else if (ts::is(name, "object_pattern") && member.empty()) {
          ts::for_named(name, [&](TSNode p) {
            if (ts::is(p, "shorthand_property_identifier_pattern")) bind(text(p), Binding{false, *spec, text(p)});
            else if (ts::is(p, "pair_pattern") && ts::is(ts::field(p, "value"), "identifier")) {
              bind(text(ts::field(p, "value")), Binding{false, *spec, text(ts::field(p, "key"))});
            }
          });
        }
        return;
      }
    }
    std::optional<Expr> v;
    if (std::optional<Expr> type = type_ref(ts::field(n, "type"))) v = std::move(type);
    else if (!ts_node_is_null(value)) v = to_expr(value);
    bind_names(name, s, ts::is(name, "identifier") && v ? &*v : nullptr);
    if (!ts_node_is_null(value)) walk(value, s, a);
  }

  void bind_names(TSNode target, int s, const Expr* value) {
    if (ts_node_is_null(target) || def(s).kind == DefKind::Class) return;
    const std::string_view t = ts_node_type(target);
    if (t == "identifier" || t == "shorthand_property_identifier_pattern") {
      const std::string name = text(target);
      def(s).locals.insert(name);
      if (value) def(s).values[name] = *value;
      else def(s).values.erase(name);
      return;
    }
    if (t == "member_expression" || t == "subscript_expression") return;
    if (t == "pair_pattern") return bind_names(ts::field(target, "value"), s, nullptr);
    if (t == "assignment_pattern" || t == "object_assignment_pattern") {
      return bind_names(ts::field(target, "left"), s, nullptr);
    }
    ts::for_named(target, [&](TSNode c) { bind_names(c, s, nullptr); });
  }

  void on_import(TSNode n) {
    const auto spec = string_from(ts::field(n, "source"));
    if (!spec) return;
    m_.imports.push_back({*spec, ts::line(n)});
    ts::for_named(n, [&](TSNode c) {
      if (ts::is(c, "import_require_clause")) {  // TypeScript: import x = require("y")
        ts::for_named(c, [&](TSNode r) {
          if (ts::is(r, "identifier")) def(0).bindings[text(r)] = Binding{true, *spec, ""};
        });
      }
      if (!ts::is(c, "import_clause")) return;
      ts::for_named(c, [&](TSNode k) {
        if (ts::is(k, "identifier")) {
          def(0).bindings[text(k)] = Binding{false, *spec, "default"};
        } else if (ts::is(k, "namespace_import")) {
          ts::for_named(k, [&](TSNode id) {
            if (ts::is(id, "identifier")) def(0).bindings[text(id)] = Binding{true, *spec, ""};
          });
        } else if (ts::is(k, "named_imports")) {
          ts::for_named(k, [&](TSNode sp) {
            if (!ts::is(sp, "import_specifier")) return;
            const std::string name = unquote(text(ts::field(sp, "name")));
            const TSNode alias = ts::field(sp, "alias");
            def(0).bindings[ts_node_is_null(alias) ? name : text(alias)] = Binding{false, *spec, name};
          });
        }
      });
    });
  }

  static std::string unquote(std::string s) {
    if (s.size() >= 2 && (s[0] == '"' || s[0] == '\'')) return s.substr(1, s.size() - 2);
    return s;
  }

  std::optional<std::string> string_from(TSNode n) {
    if (ts_node_is_null(n)) return std::nullopt;
    const Expr e = to_expr(n);
    if (e.kind != Expr::Kind::Str) return std::nullopt;
    std::string out;
    for (const auto& [hole, piece] : e.parts) out += hole ? "{}" : piece;
    return out;
  }

  void on_export(TSNode n, int s, int a) {
    bool is_default = false;
    const uint32_t count = ts_node_child_count(n);
    for (uint32_t i = 0; i < count; ++i) is_default = is_default || ts::is(ts_node_child(n, i), "default");
    const auto spec = string_from(ts::field(n, "source"));
    if (spec) m_.imports.push_back({*spec, ts::line(n)});

    const TSNode decl = ts::field(n, "declaration");
    if (!ts_node_is_null(decl)) {
      walk(decl, s, a);
      const std::string_view dt = ts_node_type(decl);
      if (dt == "function_declaration" || dt == "generator_function_declaration" || dt == "class_declaration" ||
          dt == "abstract_class_declaration") {
        const std::string name = text(ts::field(decl, "name"));
        m_.exports[is_default ? "default" : name] = {Export::Kind::Local, name, ""};
      } else if (dt == "lexical_declaration" || dt == "variable_declaration") {
        ts::for_named(decl, [&](TSNode d) {
          if (ts::is(d, "variable_declarator") && ts::is(ts::field(d, "name"), "identifier")) {
            const std::string name = text(ts::field(d, "name"));
            m_.exports[name] = {Export::Kind::Local, name, ""};
          }
        });
      }
      return;
    }
    const TSNode value = ts::field(n, "value");
    if (is_default && !ts_node_is_null(value)) {
      const std::string_view vt = ts_node_type(value);
      if (vt == "identifier") {
        m_.exports["default"] = {Export::Kind::Local, text(value), ""};
      } else if (vt == "arrow_function" || vt == "function_expression" || vt == "function") {
        on_function(value, "default", s, vt == "arrow_function");
        m_.exports["default"] = {Export::Kind::Local, "default", ""};
      } else if (vt == "class") {
        on_class(value, "default", s, a);
        m_.exports["default"] = {Export::Kind::Local, "default", ""};
      } else {
        walk(value, s, a);
      }
      return;
    }
    bool any = false;
    ts::for_named(n, [&](TSNode c) {
      if (ts::is(c, "export_clause")) {
        any = true;
        ts::for_named(c, [&](TSNode sp) {
          if (!ts::is(sp, "export_specifier")) return;
          const std::string name = unquote(text(ts::field(sp, "name")));
          const TSNode alias = ts::field(sp, "alias");
          const std::string as = ts_node_is_null(alias) ? name : unquote(text(alias));
          m_.exports[as] = spec ? Export{Export::Kind::Reexport, name, *spec} : Export{Export::Kind::Local, name, ""};
        });
      } else if (ts::is(c, "namespace_export") && spec) {
        any = true;
        ts::for_named(c, [&](TSNode id) { m_.exports[text(id)] = {Export::Kind::Namespace, "", *spec}; });
      }
    });
    if (!any && spec) m_.star_exports.push_back(*spec);  // export * from "x"
  }

  // The enclosing class for `this`: through arrow functions, stopping at plain functions.
  int this_class(int s) {
    while (s > 0 && def(s).kind == DefKind::Function) {
      const int p = def(s).parent;
      if (def(p).kind == DefKind::Class) return p;
      if (!def(s).arrow) return -1;
      s = p;
    }
    return -1;
  }

  void on_assignment(TSNode n, int s, int a) {
    const TSNode left = ts::field(n, "left");
    const TSNode right = ts::field(n, "right");
    if (ts::is(left, "member_expression")) {
      const std::string obj = text(ts::field(left, "object"));
      const std::string prop = text(ts::field(left, "property"));
      const std::string_view rt = ts_node_is_null(right) ? "" : ts_node_type(right);
      const bool fn = rt == "arrow_function" || rt == "function_expression" || rt == "function";
      if (obj == "module" && prop == "exports") {  // module.exports = ...
        if (rt == "object") {
          ts::for_named(right, [&](TSNode p) {
            if (ts::is(p, "shorthand_property_identifier")) m_.exports[text(p)] = {Export::Kind::Local, text(p), ""};
            else if (ts::is(p, "pair") && ts::is(ts::field(p, "value"), "identifier")) {
              m_.exports[unquote(text(ts::field(p, "key")))] = {Export::Kind::Local, text(ts::field(p, "value")), ""};
            }
          });
        } else if (rt == "identifier") {
          m_.exports["default"] = {Export::Kind::Local, text(right), ""};
        } else if (fn) {
          // module.exports = function audit() {}: keep the function's own name if it has one.
          std::string name = text(ts::field(right, "name"));
          if (name.empty()) name = "default";
          on_function(right, name, s, rt == "arrow_function");
          m_.exports["default"] = {Export::Kind::Local, name, ""};
          return;
        }
      } else if (obj == "exports" || obj == "module.exports") {  // exports.name = ...
        if (fn) {
          on_function(right, prop, s, rt == "arrow_function");
          m_.exports[prop] = {Export::Kind::Local, prop, ""};
          return;
        }
        if (rt == "identifier") m_.exports[prop] = {Export::Kind::Local, text(right), ""};
      } else if (obj == "this" && !ts_node_is_null(right)) {  // this.x = ...
        const int cls = this_class(s);
        if (cls >= 0) {
          auto& vals = def(cls).attr_values[prop];
          if (vals.size() < 4) vals.emplace_back(s, to_expr(right));
        }
      }
    } else if (ts::is(left, "identifier") && !ts_node_is_null(right)) {
      // Reassignment: update the value where the name is declared.
      const std::string name = text(left);
      for (int d = s; d >= 0; d = def(d).parent) {
        if (def(d).locals.count(name)) {
          def(d).values[name] = to_expr(right);
          break;
        }
      }
    }
    walk(left, s, a);
    if (!ts_node_is_null(right)) walk(right, s, a);
  }

  void on_call(TSNode n, int s, int a, bool is_new) {
    CallSite cs;
    cs.scope = s;
    cs.attr = a;
    cs.is_new = is_new;
    cs.line = ts::line(n);
    const TSNode f = ts::field(n, is_new ? "constructor" : "function");
    cs.callee = to_expr(f);
    if (!is_new && (ts::is(f, "import") || ts::text(f, src_) == "require")) {
      if (auto spec = string_arg(n)) m_.imports.push_back({*spec, cs.line});
      return;
    }
    const TSNode args = ts::field(n, "arguments");
    if (ts::is(args, "arguments")) {
      cs.shape_known = true;
      int i = 0;
      ts::for_named(args, [&](TSNode arg) {
        if (ts::is(arg, "comment")) return;
        ++cs.nargs;
        if (ts::is(arg, "spread_element")) cs.spread = true;
        if (i == 0) cs.first_arg = to_expr(arg);
        if (ts::is(arg, "identifier") || ts::is(arg, "member_expression")) cs.callbacks.push_back(to_expr(arg));
        if (i == 1) cs.body = to_expr(arg);  // axios-style: the body itself
        if (i == 1 && ts::is(arg, "object")) {
          ts::for_named(arg, [&](TSNode p) {
            if (ts::is(p, "pair") && unquote(text(ts::field(p, "key"))) == "method") {
              if (auto m = string_from(ts::field(p, "value"))) cs.method_option = *m;
            }
            // fetch-style: { body: JSON.stringify(x) }
            if (ts::is(p, "pair") && unquote(text(ts::field(p, "key"))) == "body") {
              const TSNode v = ts::field(p, "value");
              if (ts::is(v, "call_expression") && text(ts::field(v, "function")) == "JSON.stringify") {
                const TSNode sargs = ts::field(v, "arguments");
                if (!ts_node_is_null(sargs) && ts_node_named_child_count(sargs) >= 1) {
                  cs.fetch_body = to_expr(ts_node_named_child(sargs, 0));
                }
              }
            }
          });
        }
        ++i;
      });
    } else if (ts::is(args, "template_string")) {  // tagged template: sql`SELECT ...`
      cs.first_arg = to_expr(args);
    }
    m_.calls.push_back(std::move(cs));
  }

  std::optional<Expr> type_ref(TSNode annotation) {
    if (ts_node_is_null(annotation)) return std::nullopt;
    TSNode t = ts::is(annotation, "type_annotation") ? ts_node_named_child(annotation, 0) : annotation;
    if (ts::is(t, "generic_type")) t = ts::field(t, "name");
    Expr name;
    if (ts::is(t, "type_identifier")) {
      name.kind = Expr::Kind::Name;
      name.text = text(t);
    } else if (ts::is(t, "nested_type_identifier")) {  // ns.Type
      name.kind = Expr::Kind::Member;
      name.text = text(ts::field(t, "name"));
      Expr obj;
      obj.kind = Expr::Kind::Name;
      obj.text = text(ts::field(t, "module"));
      name.sub.push_back(std::move(obj));
    } else {
      return std::nullopt;
    }
    Expr e;
    e.kind = Expr::Kind::TypeRef;
    e.sub.push_back(std::move(name));
    return e;
  }

  Expr to_expr(TSNode n) {
    Expr e;
    if (ts_node_is_null(n)) return e;
    const frontends::DepthGuard guard(depth_);
    if (guard.too_deep()) return e;
    const std::string_view t = ts_node_type(n);
    if (t == "identifier" || t == "shorthand_property_identifier") {
      e.kind = Expr::Kind::Name;
      e.text = text(n);
    } else if (t == "this") {
      e.kind = Expr::Kind::This;
    } else if (t == "super") {
      e.kind = Expr::Kind::Super;
    } else if (t == "member_expression") {
      e.kind = Expr::Kind::Member;
      e.text = text(ts::field(n, "property"));
      e.sub.push_back(to_expr(ts::field(n, "object")));
    } else if (t == "subscript_expression") {
      // this[kX](): a computed member named by an identifier, matched with `[kX]() {}` methods.
      const TSNode index = ts::field(n, "index");
      if (ts::is(index, "identifier")) {
        e.kind = Expr::Kind::Member;
        e.text = "[" + text(index) + "]";
        e.sub.push_back(to_expr(ts::field(n, "object")));
      }
    } else if (t == "binary_expression") {
      const std::string op = text(ts::field(n, "operator"));
      if (op == "||" || op == "??") {
        // process.env.SHOP_URL || "http://...": configuration with a default means the default.
        const TSNode right = ts::field(n, "right");
        if (ts::is(right, "string") || ts::is(right, "template_string")) return to_expr(right);
      } else if (op == "+") {
        e.kind = Expr::Kind::Concat;
        e.sub.push_back(to_expr(ts::field(n, "left")));
        e.sub.push_back(to_expr(ts::field(n, "right")));
      }
    } else if (t == "call_expression") {
      if (ts::text(ts::field(n, "function"), src_) == "require") {
        if (auto spec = string_arg(n)) {
          e.kind = Expr::Kind::Require;
          e.text = *spec;
          return e;
        }
        // require(`./commands/${name}.js`): any project file the pattern matches.
        const TSNode args = ts::field(n, "arguments");
        if (!ts_node_is_null(args) && ts_node_named_child_count(args) == 1) {
          Expr arg = to_expr(ts_node_named_child(args, 0));
          if (arg.kind == Expr::Kind::Str && !arg.parts.empty() && !arg.parts.front().first &&
              (arg.parts.front().second.starts_with("./") || arg.parts.front().second.starts_with("../"))) {
            arg.kind = Expr::Kind::RequirePattern;
            return arg;
          }
        }
      }
      e.kind = Expr::Kind::Call;
      e.sub.push_back(to_expr(ts::field(n, "function")));
    } else if (t == "new_expression") {
      e.kind = Expr::Kind::New;
      e.sub.push_back(to_expr(ts::field(n, "constructor")));
    } else if (t == "string" || t == "template_string") {
      e.kind = Expr::Kind::Str;
      ts::for_named(n, [&](TSNode c) {
        if (ts::is(c, "string_fragment")) e.parts.emplace_back(false, text(c));
        else if (ts::is(c, "escape_sequence")) e.parts.emplace_back(false, frontends::unescape(text(c)));
        else if (ts::is(c, "template_substitution")) {
          const TSNode inner = ts_node_named_child(c, 0);
          e.parts.emplace_back(true, ts::is(inner, "identifier") ? text(inner) : "");
        }
      });
    } else if (t == "object") {
      e.kind = Expr::Kind::Object;
      ts::for_named(n, [&](TSNode p) {
        if (ts::is(p, "shorthand_property_identifier")) e.parts.emplace_back(false, text(p));
        else if (ts::is(p, "pair")) {
          const TSNode k = ts::field(p, "key");
          if (ts::is(k, "property_identifier") || ts::is(k, "string")) e.parts.emplace_back(false, unquote(text(k)));
        }
      });
    } else if (t == "parenthesized_expression" || t == "await_expression" || t == "non_null_expression" ||
               t == "as_expression" || t == "satisfies_expression") {
      if (ts_node_named_child_count(n) >= 1) return to_expr(ts_node_named_child(n, 0));
    }
    return e;
  }
};

// ===================================================================== between passes

struct DefRef {
  int mod = -1;
  int def = -1;
  bool operator==(const DefRef&) const = default;
};
struct DefRefHash {
  std::size_t operator()(const DefRef& r) const {
    return std::hash<std::uint64_t>{}((std::uint64_t(std::uint32_t(r.mod)) << 32) | std::uint32_t(r.def));
  }
};

const std::unordered_set<std::string_view>& node_builtins() {
  static const std::unordered_set<std::string_view> names = {
#include "node_builtins.inc"
  };
  return names;
}

// Does the receiver look like Node's `process` (the name, or a field named for it: this.#process)?
bool is_process_receiver(const Expr& recv) {
  auto lower = [](std::string t) {
    for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return t;
  };
  if (recv.kind != Expr::Kind::Name && recv.kind != Expr::Kind::Member) return false;
  const std::string t = lower(recv.text);
  return t == "process" || t == "#process" || t == "_process" || t == "globalthis" || t == "global";
}

// Is `name` a Node builtin's method (so `x.name()` on an unknown x is probably not a project call)?
// Names that only Node's `process` has (exit, cwd, ...) count only when the receiver looks like it:
// `yargs.exit(1)` may be a project method.
bool is_builtin_method(const std::string& name, const Expr& receiver) {
  static const std::unordered_set<std::string_view> names = {
#include "builtin_methods.inc"
  };
  static const std::unordered_set<std::string_view> process_only = {"exit", "cwd", "chdir", "umask", "uptime", "hrtime",
                                                                    "nextTick", "abort", "emitWarning"};
  if (is_process_receiver(receiver)) return true;  // process.anything() is never a project method
  if (process_only.count(name)) return false;
  return names.count(name) > 0;
}

struct Value {
  // Declared: the type from an annotation, so subclasses may be what actually runs.
  enum class Kind : std::uint8_t { Unknown, Module, Def, Instance, This, Declared, Super, ThirdParty };
  Kind kind = Kind::Unknown;
  DefRef ref;
  std::string path;  // ThirdParty: package and member path; "()" marks a call result
  // Not certain: found through a function's return value or a computed require. Alternatives:
  // every module a computed require can load (Module), every class or function they export
  // (Def), or instances of those classes (Instance). `ref` is the first of them.
  bool guess = false;
  std::vector<DefRef> alts;
  // This (and Super) inside a static method, and a class itself: the class's static members.
  bool statics = false;
};

struct NameHit {
  enum class Kind : std::uint8_t { None, Value, Local } kind = Kind::None;
  Value value;
  int scope = 0;
};

struct SpecTarget {
  int mod = -1;
  std::string third_party;  // package name
  bool builtin = false;
};

class Project {
 public:
  std::vector<ModuleInfo> mods;

  void index() {
    for (int i = 0; i < static_cast<int>(mods.size()); ++i) by_path_.emplace(mods[std::size_t(i)].path, i);
    for (int m = 0; m < static_cast<int>(mods.size()); ++m) {
      const auto& defs = mods[std::size_t(m)].defs;
      for (int d = 1; d < static_cast<int>(defs.size()); ++d) {
        const Def& df = defs[std::size_t(d)];
        if (df.kind == DefKind::Function && !df.anonymous &&
            defs[std::size_t(df.parent)].kind == DefKind::Class) {
          methods_by_name_[df.name].push_back({m, d});
        }
      }
    }
    for (int m = 0; m < static_cast<int>(mods.size()); ++m) {
      const auto& defs = mods[std::size_t(m)].defs;
      for (int d = 1; d < static_cast<int>(defs.size()); ++d) {
        const Def& df = defs[std::size_t(d)];
        if (df.kind != DefKind::Class || !df.base) continue;
        const Value v = callable(resolve_expr(m, named_scope(m, df.parent), *df.base, 0));
        if (v.kind == Value::Kind::Def && def(v.ref).kind == DefKind::Class && !(v.ref == DefRef{m, d})) {
          bases_[{m, d}] = v.ref;
          subclasses_[v.ref].push_back({m, d});
        } else if (!(df.base->kind == Expr::Kind::Name && (df.base->text == "Object" || df.base->text == "Error"))) {
          outside_base_.insert({m, d});  // a base outside the project may call methods by name
        }
      }
    }
  }

  bool has_outside_base(DefRef cls, int depth = 0) const {
    for (; depth < 16; ++depth) {
      if (outside_base_.count(cls)) return true;
      const auto b = base_of(cls);
      if (!b) return false;
      cls = *b;
    }
    return false;
  }

  const Def& def(DefRef r) const { return mods[std::size_t(r.mod)].defs[std::size_t(r.def)]; }

  int named_scope(int m, int s) const {
    while (s > 0 && mods[std::size_t(m)].defs[std::size_t(s)].anonymous) s = mods[std::size_t(m)].defs[std::size_t(s)].parent;
    return s;
  }

  std::string id(DefRef r) const {
    const ModuleInfo& m = mods[std::size_t(r.mod)];
    const Def& d = def(r);
    return "js:" + m.path + (d.qual.empty() ? "" : "#" + d.qual);
  }

  SpecTarget resolve_spec(int from, const std::string& spec_in) const {
    SpecTarget t;
    std::string spec = spec_in;
    if (spec.starts_with("node:")) {
      t.builtin = true;
      return t;
    }
    if (spec.starts_with("./") || spec.starts_with("../") || spec == "." || spec == "..") {
      const fs::path dir = fs::path(mods[std::size_t(from)].path).parent_path();
      t.mod = find_file((dir / spec).lexically_normal().generic_string());
      return t;
    }
    if (spec.starts_with("/")) return t;
    const std::string top = spec.substr(0, spec.find('/'));
    if (node_builtins().count(top)) {
      t.builtin = true;
      return t;
    }
    // Bare specifiers that name a project path (baseUrl-style imports) resolve to it.
    t.mod = find_file(fs::path(spec).lexically_normal().generic_string());
    if (t.mod >= 0) return t;
    if (spec.starts_with("@")) {
      const auto second = spec.find('/', spec.find('/') + 1);
      t.third_party = spec.substr(0, second);
    } else {
      t.third_party = top;
    }
    return t;
  }

  // ---- name resolution ----

  Value resolve_export(int m, const std::string& name, int depth) const {
    if (depth > 12 || m < 0) return {};
    const ModuleInfo& mod = mods[std::size_t(m)];
    if (auto it = mod.exports.find(name); it != mod.exports.end()) {
      const Export& ex = it->second;
      if (ex.kind == Export::Kind::Local) {
        const NameHit hit = resolve_name(m, 0, ex.name, depth + 1);
        return hit.kind == NameHit::Kind::Value ? hit.value : Value{};
      }
      const SpecTarget t = resolve_spec(m, ex.spec);
      if (ex.kind == Export::Kind::Namespace) {
        return t.mod >= 0 ? module_value(t.mod) : t.third_party.empty() ? Value{} : third_party(t.third_party);
      }
      if (t.mod >= 0) return resolve_export(t.mod, ex.name, depth + 1);
      return t.third_party.empty() ? Value{} : third_party(t.third_party + "." + ex.name);
    }
    for (const std::string& star : mod.star_exports) {
      const SpecTarget t = resolve_spec(m, star);
      if (t.mod < 0 || t.mod == m) continue;
      Value v = resolve_export(t.mod, name, depth + 1);
      if (v.kind != Value::Kind::Unknown) return v;
    }
    // Lenient: a top-level definition by that name, even if the export wasn't recognised.
    if (auto it = mod.defs[0].children.find(name); it != mod.defs[0].children.end()) return def_value({m, it->second});
    // CommonJS interop: the default import of a module without one is the whole module.
    if (name == "default" && depth > 0) return module_value(m);
    return {};
  }

  Value resolve_binding(int m, const Binding& b, int depth) const {
    const SpecTarget t = resolve_spec(m, b.spec);
    if (t.builtin) return {};
    if (t.mod < 0) {
      if (t.third_party.empty()) return {};
      return third_party(b.ns || b.name == "default" ? t.third_party : t.third_party + "." + b.name);
    }
    if (b.ns) return module_value(t.mod);
    return resolve_export(t.mod, b.name, depth + 1);
  }

  NameHit resolve_name(int m, int scope, const std::string& name, int depth) const {
    const auto& defs = mods[std::size_t(m)].defs;
    for (int s = scope; s >= 0; s = defs[std::size_t(s)].parent) {
      const Def& d = defs[std::size_t(s)];
      if (d.kind == DefKind::Class) {  // `var A = class _A {}`: _A names the class inside its body
        if (!d.inner_name.empty() && d.inner_name == name) return {NameHit::Kind::Value, def_value({m, s}), s};
        continue;
      }
      if (auto it = d.children.find(name); it != d.children.end()) {
        return {NameHit::Kind::Value, def_value({m, it->second}), s};
      }
      if (auto it = d.bindings.find(name); it != d.bindings.end()) {
        return {NameHit::Kind::Value, resolve_binding(m, it->second, depth + 1), s};
      }
      if (d.locals.count(name)) return {NameHit::Kind::Local, {}, s};
    }
    return {};
  }

  // `this` in scope s: the class of the nearest method, through arrow functions.
  std::optional<DefRef> this_class(int m, int s) const {
    const auto& defs = mods[std::size_t(m)].defs;
    while (s > 0 && defs[std::size_t(s)].kind == DefKind::Function) {
      const int p = defs[std::size_t(s)].parent;
      if (defs[std::size_t(p)].kind == DefKind::Class) return DefRef{m, p};
      if (!defs[std::size_t(s)].arrow) return std::nullopt;
      s = p;
    }
    return std::nullopt;
  }

  // Is `this` in scope s that of a static method (so it is the class itself)?
  bool in_static(int m, int s) const {
    const auto& defs = mods[std::size_t(m)].defs;
    while (s > 0 && defs[std::size_t(s)].kind == DefKind::Function) {
      const int p = defs[std::size_t(s)].parent;
      if (defs[std::size_t(p)].kind == DefKind::Class) return defs[std::size_t(s)].is_static;
      if (!defs[std::size_t(s)].arrow) return false;
      s = p;
    }
    return false;
  }

  Value resolve_expr(int m, int scope, const Expr& e, int depth) const {
    if (depth > 10) return {};
    switch (e.kind) {
      case Expr::Kind::Name: {
        const NameHit hit = resolve_name(m, scope, e.text, depth);
        if (hit.kind == NameHit::Kind::Value) return hit.value;
        if (hit.kind != NameHit::Kind::Local) return {};
        const Def& d = mods[std::size_t(m)].defs[std::size_t(hit.scope)];
        if (auto it = d.values.find(e.text); it != d.values.end()) return resolve_expr(m, hit.scope, it->second, depth + 1);
        return {};
      }
      case Expr::Kind::This:
        if (auto cls = this_class(m, scope)) return {Value::Kind::This, *cls, {}, false, {}, in_static(m, scope)};
        return {};
      case Expr::Kind::Super:
        if (auto cls = this_class(m, scope)) return {Value::Kind::Super, *cls, {}, false, {}, in_static(m, scope)};
        return {};
      case Expr::Kind::Member:
        return member_of(resolve_expr(m, scope, e.sub[0], depth + 1), e.text, depth);
      case Expr::Kind::Require: {
        const SpecTarget t = resolve_spec(m, e.text);
        if (t.mod >= 0) return module_value(t.mod);
        return t.third_party.empty() ? Value{} : third_party(t.third_party);
      }
      case Expr::Kind::RequirePattern:
        return pattern_modules(m, e);
      case Expr::Kind::New: {
        const Value c = callable(resolve_expr(m, scope, e.sub[0], depth + 1), depth);
        if (c.kind == Value::Kind::Def && def(c.ref).kind == DefKind::Class) {
          Value v{Value::Kind::Instance, c.ref, {}, c.guess, {}};
          for (const DefRef& r : c.alts) {
            if (def(r).kind == DefKind::Class) v.alts.push_back(r);
          }
          return v;
        }
        if (c.kind == Value::Kind::ThirdParty) return third_party(c.path + "()");
        return {};
      }
      case Expr::Kind::Call: {
        const Value f = callable(resolve_expr(m, scope, e.sub[0], depth + 1), depth);
        if (f.kind == Value::Kind::ThirdParty) return third_party(f.path + "()");
        // A project function: what it returns, if a return statement names a module, a class, a
        // function or an instance (factories, `static cmd(c) { return require(...) }`).
        if (f.kind == Value::Kind::Def && def(f.ref).kind == DefKind::Function && f.alts.empty()) {
          for (const Expr& r : def(f.ref).returns) {
            Value v = resolve_expr(f.ref.mod, f.ref.def, r, depth + 2);
            if (v.kind == Value::Kind::This) continue;  // `return this`: the receiver, unknown here
            if (v.kind == Value::Kind::Module || v.kind == Value::Kind::Def || v.kind == Value::Kind::Instance) {
              v.guess = true;
              return v;
            }
          }
        }
        return {};
      }
      case Expr::Kind::TypeRef: {
        const Value t = resolve_expr(m, scope, e.sub[0], depth + 1);
        if (t.kind == Value::Kind::Def && def(t.ref).kind == DefKind::Class) return {Value::Kind::Declared, t.ref, {}, false, {}};
        return {};
      }
      default:
        return {};
    }
  }

  // Calling or constructing a module means its default export (module.exports = X).
  Value callable(Value v, int depth = 0) const {
    if (v.kind != Value::Kind::Module) return v;
    if (v.alts.empty()) {
      Value d = resolve_export(v.ref.mod, "default", depth + 1);
      d.guess = d.guess || v.guess;
      return d;
    }
    Value out;
    for (const DefRef& alt : v.alts) {
      const Value d = resolve_export(alt.mod, "default", depth + 1);
      if (d.kind != Value::Kind::Def) continue;
      if (out.kind == Value::Kind::Unknown) out = {Value::Kind::Def, d.ref, {}, true, {}};
      out.alts.push_back(d.ref);
    }
    return out;
  }

  // The project files a computed require can load: its literal pieces, with any file name (no
  // '/') in each hole. At most 200; none if the pattern is too loose to be useful.
  Value pattern_modules(int m, const Expr& e) const {
    std::string spec;
    for (const auto& [hole, piece] : e.parts) spec += hole ? std::string("\x01") : piece;
    const fs::path dir = fs::path(mods[std::size_t(m)].path).parent_path();
    const std::string full = (dir / spec).lexically_normal().generic_string();
    std::string re;
    for (char c : full) {
      if (c == '\x01') re += "[^/]+";
      else if (std::isalnum(static_cast<unsigned char>(c)) || c == '/' || c == '_' || c == '-') re += c;
      else re += std::string("\\") + c;
    }
    re += R"((\.[mc]?[jt]sx?|/index\.[mc]?[jt]sx?)?)";
    const std::regex pattern(re);
    Value v;
    for (const auto& [path, i] : by_path_) {
      if (i == m || !std::regex_match(path, pattern)) continue;
      v.alts.push_back({i, 0});
      if (v.alts.size() > 200) return {};
    }
    if (v.alts.empty()) return {};
    std::sort(v.alts.begin(), v.alts.end(), [](const DefRef& a, const DefRef& b) { return a.mod < b.mod; });
    v.kind = Value::Kind::Module;
    v.ref = v.alts.front();
    v.guess = true;
    return v;
  }

  Value member_of(const Value& obj, const std::string& name, int depth) const {
    switch (obj.kind) {
      case Value::Kind::Module:
        return resolve_export(obj.ref.mod, name, depth + 1);
      case Value::Kind::Def:
        if (def(obj.ref).kind != DefKind::Class) return {};
        [[fallthrough]];
      case Value::Kind::Instance:
      case Value::Kind::This:
      case Value::Kind::Declared:
        if (name == "constructor" && obj.kind != Value::Kind::Def) return def_value(obj.ref);  // this.constructor.m()
        if (auto mth = lookup_method(obj.ref, name, 0, obj.kind == Value::Kind::Def || obj.statics)) return def_value(*mth);
        if (obj.kind == Value::Kind::Def || obj.statics) return {};
        return lookup_attr(obj.ref, name, depth + 1);
      case Value::Kind::Super:
        if (auto b = base_of(obj.ref)) {
          if (auto mth = lookup_method(*b, name, 0, obj.statics)) return def_value(*mth);
        }
        return {};
      case Value::Kind::ThirdParty:
        return third_party(obj.path + "." + name);
      default:
        return {};
    }
  }

  // statics: look among the class's static members (`C.make()`), not its instance members.
  std::optional<DefRef> lookup_method(DefRef cls, const std::string& name, int depth = 0, bool statics = false) const {
    if (depth > 32) return std::nullopt;
    const Def& c = def(cls);
    if (auto it = c.children.find(statics ? "static:" + name : name); it != c.children.end()) return DefRef{cls.mod, it->second};
    if (auto b = base_of(cls)) return lookup_method(*b, name, depth + 1, statics);
    return std::nullopt;
  }

  Value lookup_attr(DefRef cls, const std::string& name, int depth) const {
    if (depth > 10) return {};
    const Def& c = def(cls);
    if (auto it = c.attr_values.find(name); it != c.attr_values.end()) {
      for (const auto& [scope, expr] : it->second) {
        Value v = resolve_expr(cls.mod, scope, expr, depth + 1);
        if (v.kind != Value::Kind::Unknown) return v;
      }
    }
    if (auto b = base_of(cls)) return lookup_attr(*b, name, depth + 1);
    return {};
  }

  std::unordered_set<DefRef, DefRefHash> outside_base_;

  std::optional<DefRef> base_of(DefRef cls) const {
    auto it = bases_.find(cls);
    if (it == bases_.end()) return std::nullopt;
    return it->second;
  }

  std::vector<DefRef> descendants(DefRef cls) const {
    std::vector<DefRef> out;
    std::unordered_set<DefRef, DefRefHash> seen{cls};
    std::vector<DefRef> todo{cls};
    while (!todo.empty()) {
      const DefRef c = todo.back();
      todo.pop_back();
      if (auto it = subclasses_.find(c); it != subclasses_.end()) {
        for (const DefRef& s : it->second) {
          if (seen.insert(s).second) {
            out.push_back(s);
            todo.push_back(s);
          }
        }
      }
    }
    return out;
  }

  const std::vector<DefRef>* methods_named(const std::string& name) const {
    auto it = methods_by_name_.find(name);
    return it == methods_by_name_.end() ? nullptr : &it->second;
  }

  std::optional<std::string> eval_str(int m, int scope, const Expr& e, int depth) const {
    if (depth > 8) return std::nullopt;
    if (e.kind == Expr::Kind::Str) {
      std::string out;
      for (const auto& [hole, piece] : e.parts) {
        if (!hole) {
          out += piece;
          continue;
        }
        std::optional<std::string> v;
        if (!piece.empty()) v = eval_str(m, scope, Expr{Expr::Kind::Name, piece, {}, {}}, depth + 1);
        out += v ? *v : "{}";
      }
      return out;
    }
    if (e.kind == Expr::Kind::Concat) {  // a + b: an unknown right side is a hole, like `${x}`
      const auto left = eval_str(m, scope, e.sub[0], depth + 1);
      if (!left) return std::nullopt;
      const auto right = eval_str(m, scope, e.sub[1], depth + 1);
      return *left + (right ? *right : "{}");
    }
    if (e.kind != Expr::Kind::Name) return std::nullopt;
    const auto& defs = mods[std::size_t(m)].defs;
    for (int s = scope; s >= 0; s = defs[std::size_t(s)].parent) {
      const Def& d = defs[std::size_t(s)];
      if (d.kind == DefKind::Class) continue;
      if (auto it = d.values.find(e.text); it != d.values.end()) return eval_str(m, s, it->second, depth + 1);
      if (d.locals.count(e.text)) return std::nullopt;
      if (auto it = d.bindings.find(e.text); it != d.bindings.end() && !it->second.ns) {
        const SpecTarget t = resolve_spec(m, it->second.spec);
        if (t.mod < 0) return std::nullopt;
        const auto ex = mods[std::size_t(t.mod)].exports.find(it->second.name);
        const std::string local = ex != mods[std::size_t(t.mod)].exports.end() &&
                                          ex->second.kind == Export::Kind::Local
                                      ? ex->second.name
                                      : it->second.name;
        return eval_str(t.mod, 0, Expr{Expr::Kind::Name, local, {}, {}}, depth + 1);
      }
    }
    return std::nullopt;
  }

 private:
  std::unordered_map<std::string, int> by_path_;
  std::unordered_map<DefRef, DefRef, DefRefHash> bases_;
  std::unordered_map<DefRef, std::vector<DefRef>, DefRefHash> subclasses_;
  std::unordered_map<std::string, std::vector<DefRef>> methods_by_name_;

  static Value module_value(int i) { return {Value::Kind::Module, {i, 0}, {}, false, {}}; }
  static Value def_value(DefRef r) { return {Value::Kind::Def, r, {}, false, {}}; }
  static Value third_party(std::string path) { return {Value::Kind::ThirdParty, {}, std::move(path), false, {}}; }

  // Node / bundler resolution: the path itself, with an extension, or its index file. A ".js"
  // import may name a ".ts" source (TypeScript's ESM convention).
  int find_file(const std::string& p) const {
    static const char* kExts[] = {".ts", ".tsx", ".js", ".jsx", ".mjs", ".cjs", ".mts", ".cts"};
    auto at = [&](const std::string& q) -> int {
      auto it = by_path_.find(q);
      return it == by_path_.end() ? -1 : it->second;
    };
    if (int i = at(p); i >= 0) return i;
    for (const char* ext : kExts) {
      if (int i = at(p + ext); i >= 0) return i;
    }
    for (const char* js : {".js", ".jsx", ".mjs", ".cjs"}) {
      if (p.ends_with(js)) {
        const std::string stem = p.substr(0, p.size() - std::string_view(js).size());
        for (const char* ext : {".ts", ".tsx", ".mts", ".cts"}) {
          if (int i = at(stem + ext); i >= 0) return i;
        }
      }
    }
    for (const char* ext : kExts) {
      if (int i = at(p + "/index" + ext); i >= 0) return i;
    }
    return -1;
  }
};

// ===================================================================== pass 2

struct EdgeOut {
  std::string from, to;
  EdgeKind kind = EdgeKind::Calls;
  Confidence confidence = Confidence::Exact;
  std::uint32_t line = 0;
  nlohmann::json attrs = nlohmann::json::object();
  std::optional<Node> new_node;
};

class Linker {
 public:
  Linker(const Project& p, int m) : p_(p), m_(m), mod_(p.mods[std::size_t(m)]) {}

  std::vector<EdgeOut> run() {
    for (int d = 1; d < static_cast<int>(mod_.defs.size()); ++d) {
      const Def& df = mod_.defs[std::size_t(d)];
      if (df.anonymous) continue;
      emit(id(p_.named_scope(m_, df.parent)), id(d), EdgeKind::Defines, Confidence::Exact, df.line);
    }
    for (const ImportRef& imp : mod_.imports) on_import(imp);
    for (const CallSite& cs : mod_.calls) on_call(cs);
    return std::move(out_);
  }

 private:
  const Project& p_;
  int m_;
  const ModuleInfo& mod_;
  std::vector<EdgeOut> out_;

  std::string id(int def) const { return p_.id({m_, def}); }

  void emit(std::string from, std::string to, EdgeKind kind, Confidence c, std::uint32_t line,
            nlohmann::json attrs = nlohmann::json::object(), std::optional<Node> node = std::nullopt) {
    out_.push_back({std::move(from), std::move(to), kind, c, line, std::move(attrs), std::move(node)});
  }

  void on_import(const ImportRef& imp) {
    const SpecTarget t = p_.resolve_spec(m_, imp.spec);
    if (t.mod >= 0) {
      if (t.mod != m_) emit(id(0), p_.id({t.mod, 0}), EdgeKind::Imports, Confidence::Exact, imp.line);
      return;
    }
    if (t.third_party.empty()) return;
    Node n;
    n.id = "js:" + t.third_party;
    n.kind = NodeKind::Module;
    n.name = t.third_party;
    n.frontend = "js";
    n.attrs = {{"third_party", true}};
    std::string to = n.id;
    emit(id(0), std::move(to), EdgeKind::Imports, Confidence::Exact, imp.line, nlohmann::json::object(), std::move(n));
  }

  std::vector<std::pair<const char*, DefRef>> alts_;  // set per call site by method_calls

  void call_edge(const CallSite& cs, DefRef target, Confidence c, const char* via = nullptr,
                 const char* narrowed_by = nullptr, const nlohmann::json* extra = nullptr) {
    const Def& d = p_.def(target);
    if (d.anonymous || (d.kind != DefKind::Function && d.kind != DefKind::Class)) return;
    nlohmann::json attrs = nlohmann::json::object();
    if (via) attrs["via"] = via;
    if (narrowed_by) attrs["narrowed_by"] = narrowed_by;
    if (extra) attrs.update(*extra);
    {
      std::vector<std::string> rules;  // other rules that resolve to this target: recorded only
      for (const auto& [rule, t] : alts_) {
        if (t == target) rules.push_back(rule);
      }
      frontends::set_also_via(attrs, std::move(rules), via);
    }
    emit(id(cs.attr), p_.id(target), EdgeKind::Calls, c, cs.line, std::move(attrs));
  }

  // The only two candidates are a class's static and instance member of one name (C.static.m and
  // C.m): the receiver's form says which. A capitalised name or `this.constructor` is the class
  // (static); a member access (this.parser) or a lowercase name is an instance. Else no guess.
  // What the receiver's form says: true for a class (static), false for an instance, none if unclear.
  static std::optional<bool> receiver_is_class(const Expr& recv) {
    if (recv.kind == Expr::Kind::Name && !recv.text.empty()) return std::isupper(static_cast<unsigned char>(recv.text[0])) != 0;
    if (recv.kind == Expr::Kind::Member) return recv.text == "constructor";
    return std::nullopt;
  }

  bool narrow_static_instance(const CallSite& cs, const std::vector<DefRef>& ms) {
    const Def& a = p_.def(ms[0]);
    const Def& b = p_.def(ms[1]);
    if (ms[0].mod != ms[1].mod || a.parent != b.parent || a.is_static == b.is_static) return false;
    const auto want_static = receiver_is_class(cs.callee.sub[0]);
    if (!want_static) return false;
    call_edge(cs, a.is_static == *want_static ? ms[0] : ms[1], Confidence::Inferred, "unique_method_name", "receiver_form");
    return true;
  }

  // Whether the argument count fits (JavaScript allows any, so this is evidence, not a rule: a
  // call is expected to pass at least the required parameters and no more than are declared).
  static bool fits(const Sig& sig, const CallSite& cs) {
    return cs.nargs >= sig.required && (sig.max < 0 || cs.nargs <= sig.max);
  }

  // Several classes define a method of this name and the receiver is unknown: narrow by argument
  // count, TypeScript overload signatures and the receiver's form. One to three left: an edge to
  // each; more: none.
  void overload_set(const CallSite& cs, const std::vector<DefRef>& ms, const std::string& name) {
    if (name == "constructor") return;
    std::vector<DefRef> cand = ms;
    std::vector<std::string> by;
    auto narrow = [&](const char* kind, auto keep) {
      std::vector<DefRef> out;
      for (const DefRef& r : cand) {
        if (keep(r, p_.def(r))) out.push_back(r);
      }
      if (out.size() < cand.size()) by.emplace_back(kind);
      cand = std::move(out);
    };
    if (cs.shape_known && !cs.spread) {
      narrow("arg_count", [&](const DefRef&, const Def& d) { return fits(d.sig, cs); });
      narrow("overload_signature", [&](const DefRef& r, const Def& d) {
        const auto& ov = p_.def({r.mod, d.parent}).overloads;
        const auto it = ov.find(d.is_static ? "static:" + d.name : d.name);
        if (it == ov.end() || it->second.empty()) return true;
        return std::any_of(it->second.begin(), it->second.end(), [&](const Sig& sg) { return fits(sg, cs); });
      });
    }
    if (const auto want_static = receiver_is_class(cs.callee.sub[0])) {
      narrow("receiver_form", [&](const DefRef&, const Def& d) { return d.is_static == *want_static; });
    }
    // A receiver named after one of the classes (`option.name()`, `this.tokenizer.br()`).
    const Expr& recv = cs.callee.sub[0];
    if ((recv.kind == Expr::Kind::Name || recv.kind == Expr::Kind::Member) && !recv.text.empty()) {
      std::vector<DefRef> named;
      for (const DefRef& r : cand) {
        if (frontends::name_hints_class(recv.text, p_.def({r.mod, p_.def(r).parent}).name)) named.push_back(r);
      }
      if (!named.empty() && named.size() < cand.size()) {
        cand = std::move(named);
        by.emplace_back("receiver_name");
      }
    }
    if (cand.empty() || cand.size() > frontends::kMaxOverloadCandidates) return;
    if (by.empty()) {  // nothing told the candidates apart: evidence on the caller, no edge
      std::vector<std::string> ids;
      for (const DefRef& r : cand) ids.push_back(p_.id(r));
      emit(id(cs.attr), "?unresolved:" + name + ":" + std::to_string(cs.line), EdgeKind::Calls, Confidence::Inferred, cs.line,
           {{"__unresolved", frontends::unresolved_entry(name, cs.line, ids)}});
      return;
    }
    nlohmann::json extra = nlohmann::json::object();
    frontends::set_overload_attrs(extra, by, cand.size());
    for (const DefRef& r : cand) call_edge(cs, r, Confidence::Inferred, "overload_set", nullptr, &extra);
  }

  void method_calls(const CallSite& cs, const Value& obj, const std::string& name) {
    alts_.clear();
    // The method-name rule, for the record, when the receiver's type already found the target.
    if (obj.kind != Value::Kind::Unknown && !name.starts_with("[") && !name.starts_with("#") &&
        !is_builtin_method(name, cs.callee.sub[0])) {
      if (const auto* ms = p_.methods_named(name); ms && ms->size() == 1) alts_.emplace_back("unique_method_name", ms->front());
    }
    switch (obj.kind) {
      case Value::Kind::This:
      case Value::Kind::Declared: {
        const bool declared = obj.kind == Value::Kind::Declared;
        if (auto mth = p_.lookup_method(obj.ref, name, 0, obj.statics)) {
          call_edge(cs, *mth, declared ? Confidence::Inferred : Confidence::Exact, declared ? "type_annotation" : nullptr);
        } else if (const Value attr = p_.lookup_attr(obj.ref, name, 0); !obj.statics && attr.kind == Value::Kind::Def) {
          call_edge(cs, attr.ref, Confidence::Inferred, "local_type");
        }
        for (const DefRef& sub : p_.descendants(obj.ref)) {
          const Def& sd = p_.def(sub);
          if (auto it = sd.children.find(obj.statics ? "static:" + name : name); it != sd.children.end()) {
            call_edge(cs, {sub.mod, it->second}, Confidence::Inferred, "override");
          }
        }
        return;
      }
      case Value::Kind::Instance:
        if (!obj.alts.empty()) {  // one of several classes (a computed require)
          for (const DefRef& cls : obj.alts) {
            if (auto mth = p_.lookup_method(cls, name)) call_edge(cs, *mth, Confidence::Inferred, "computed_require");
          }
          return;
        }
        if (auto mth = p_.lookup_method(obj.ref, name)) {
          if (obj.guess) call_edge(cs, *mth, Confidence::Inferred, "return_value");
          else if (cs.callee.sub[0].kind == Expr::Kind::New) {
            alts_.emplace_back("local_type", *mth);  // the receiver is typed either way
            call_edge(cs, *mth, Confidence::Exact);
          }
          else call_edge(cs, *mth, Confidence::Inferred, "local_type");
        }
        return;
      case Value::Kind::Unknown:
        if (!name.starts_with("[") && !name.starts_with("#") && !is_builtin_method(name, cs.callee.sub[0])) {
          if (const auto* ms = p_.methods_named(name); ms && ms->size() == 1) {
            call_edge(cs, ms->front(), Confidence::Inferred, "unique_method_name");
          } else if (ms && ms->size() > 1) {
            if (ms->size() != 2 || !narrow_static_instance(cs, *ms)) overload_set(cs, *ms, name);
          }
        }
        return;
      default: {
        const Value v = p_.member_of(obj, name, 0);
        if (v.kind == Value::Kind::Def) call_edge(cs, v.ref, Confidence::Exact);
        else if (v.kind == Value::Kind::ThirdParty) try_http(cs, v.path);
        return;
      }
    }
  }

  // Sync methods that call a function they're given from the caller: xs.sort(byName),
  // xs.map(toRow)... An edge to each project function passed, inferred. (Promise .then runs the
  // callback later, from elsewhere, and isn't one of them.)
  void callbacks(const CallSite& cs) {
    static const std::unordered_set<std::string_view> takers = {
        "map", "filter", "forEach", "reduce", "reduceRight", "sort", "toSorted", "find", "findIndex", "findLast",
        "findLastIndex", "some", "every", "flatMap", "replace", "replaceAll", "from"};
    if (cs.callbacks.empty() || cs.callee.kind != Expr::Kind::Member || !takers.count(cs.callee.text)) return;
    for (const Expr& a : cs.callbacks) {
      const Value v = p_.resolve_expr(m_, cs.scope, a, 0);
      if (v.kind == Value::Kind::Def && p_.def(v.ref).kind == DefKind::Function) {
        call_edge(cs, v.ref, Confidence::Inferred, "callback");
      }
    }
  }

  // Edges to a callee that may be one of several (a computed require), or came through a
  // function's return value.
  void guessed_edges(const CallSite& cs, const Value& v) {
    if (!v.alts.empty()) {
      for (const DefRef& r : v.alts) call_edge(cs, r, Confidence::Inferred, "computed_require");
    } else {
      call_edge(cs, v.ref, Confidence::Inferred, "return_value");
    }
  }

  void on_call(const CallSite& cs) {
    alts_.clear();
    const Expr& callee = cs.callee;
    callbacks(cs);
    if (cs.is_new) {
      const Value v = p_.callable(p_.resolve_expr(m_, cs.scope, callee, 0));
      if (v.kind == Value::Kind::Def) {
        if (v.guess) guessed_edges(cs, v);
        else call_edge(cs, v.ref, Confidence::Exact);
      }
      return;
    }
    if (callee.kind == Expr::Kind::Member && try_sql(cs)) return;
    if (callee.kind == Expr::Kind::Super) {  // super(...) runs the parent's constructor
      if (auto cls = p_.this_class(m_, cs.scope)) {
        if (auto base = p_.base_of(*cls)) {
          if (auto ctor = p_.lookup_method(*base, "constructor")) call_edge(cs, *ctor, Confidence::Exact);
        }
      }
      return;
    }
    if (callee.kind == Expr::Kind::Member) {
      return method_calls(cs, p_.resolve_expr(m_, cs.scope, callee.sub[0], 0), callee.text);
    }
    if (callee.kind == Expr::Kind::Name) {
      const NameHit hit = p_.resolve_name(m_, cs.scope, callee.text, 0);
      if (hit.kind == NameHit::Kind::None && callee.text == "fetch") return http_edge(cs, "GET", true);
    }
    const Value v = p_.callable(p_.resolve_expr(m_, cs.scope, callee, 0));
    if (v.kind == Value::Kind::Def) {
      if (v.guess) guessed_edges(cs, v);
      else call_edge(cs, v.ref, Confidence::Exact);
    } else if (v.kind == Value::Kind::ThirdParty) {
      try_http(cs, v.path);
    }
  }

  bool try_sql(const CallSite& cs) {
    static const std::unordered_set<std::string> kSql = {"query", "execute", "raw", "prepare", "run", "all", "exec", "unsafe"};
    if (!kSql.count(cs.callee.text) || !cs.first_arg) return false;
    const auto sql = p_.eval_str(m_, cs.scope, *cs.first_arg, 0);
    if (!sql) return false;
    const SqlTables t = sql_tables(*sql);
    if (t.reads.empty() && t.writes.empty()) return false;
    auto store = [&](const std::string& table, EdgeKind kind) {
      std::string store_id = sql_store_id(table);
      std::string name = store_id.substr(4);  // without "sql:"
      Node n = sql_store_node(std::move(store_id), std::move(name), "js");
      std::string to = n.id;
      nlohmann::json attrs = nlohmann::json::object();
      for (const auto& [tbl, cols] : t.columns) {
        if (tbl == table) attrs["columns"] = cols;
      }
      for (const auto& [tbl, keys] : t.keys) {
        if (tbl == table) attrs["keys"] = keys;  // declared PRIMARY KEY / UNIQUE: identity keys
      }
      emit(id(cs.attr), std::move(to), kind, Confidence::Exact, cs.line, std::move(attrs), std::move(n));
    };
    for (const auto& r : t.reads) store(r, EdgeKind::Reads);
    for (const auto& w : t.writes) store(w, EdgeKind::Writes);
    return true;
  }

  void try_http(const CallSite& cs, const std::string& path) {
    if (path == "node-fetch" || path == "cross-fetch" || path == "undici.fetch" || path == "node-fetch.default") {
      return http_edge(cs, "GET", true);
    }
    const auto dot = path.find('.');
    if (dot == std::string::npos || path.substr(0, dot) != "axios") return;
    const std::string method = path.substr(dot + 1);
    static const std::unordered_set<std::string> kMethods = {"get", "head", "options", "post", "put", "patch", "delete"};
    if (!kMethods.count(method)) return;
    http_edge(cs, to_upper(method), false);
  }

  void http_edge(const CallSite& cs, std::string method, bool fetch_style) {
    if (fetch_style && !cs.method_option.empty()) {
      method = to_upper(cs.method_option);
    }
    if (!cs.first_arg) return;
    const auto url = p_.eval_str(m_, cs.scope, *cs.first_arg, 0);
    if (!url) return;
    std::string node_id = http_node_id(*url);
    if (node_id.empty()) node_id = frontends::relative_endpoint(*url);  // fetch("/api/orders"): the page's own server
    if (node_id.empty()) return;
    Node n = http_external_node(node_id, "js");
    const Confidence c = n.confidence;
    const bool reads = method == "GET" || method == "HEAD" || method == "OPTIONS";
    nlohmann::json attrs = {{"method", method}};
    const std::optional<Expr>& body = fetch_style ? cs.fetch_body : cs.body;
    if (!reads && body) {
      if (const auto keys = object_keys(cs, *body); !keys.empty()) attrs["fields"] = keys;
    }
    emit(id(cs.attr), node_id, reads ? EdgeKind::Reads : EdgeKind::SendsTo, c, cs.line, std::move(attrs), std::move(n));
  }

  // The keys of an object literal, or of the one a local name is bound to.
  std::vector<std::string> object_keys(const CallSite& cs, const Expr& e) const {
    const Expr* obj = &e;
    if (e.kind == Expr::Kind::Name) {
      const NameHit hit = p_.resolve_name(m_, cs.scope, e.text, 0);
      if (hit.kind != NameHit::Kind::Local) return {};
      const Def& d = mod_.defs[std::size_t(hit.scope)];
      auto it = d.values.find(e.text);
      if (it == d.values.end()) return {};
      obj = &it->second;
    }
    if (obj->kind != Expr::Kind::Object) return {};
    std::vector<std::string> keys;
    for (const auto& [_, k] : obj->parts) keys.push_back(k);
    return keys;
  }
};

const TSLanguage* language_for(const fs::path& p) {
  const std::string ext = p.extension().string();
  if (ext == ".ts" || ext == ".mts" || ext == ".cts") return tree_sitter_typescript();
  if (ext == ".tsx") return tree_sitter_tsx();
  return tree_sitter_javascript();
}

}  // namespace

bool is_js_source(const fs::path& rel) {
  const std::string name = rel.filename().string();
  if (name.ends_with(".d.ts") || name.ends_with(".min.js")) return false;
  const std::string ext = rel.extension().string();
  return ext == ".js" || ext == ".jsx" || ext == ".mjs" || ext == ".cjs" || ext == ".ts" || ext == ".tsx" ||
         ext == ".mts" || ext == ".cts";
}

Graph extract_js_files(const fs::path& root, const std::vector<fs::path>& rel_files, JsStats* stats, unsigned threads) {
  std::vector<fs::path> files;
  for (const auto& f : rel_files) {
    if (is_js_source(f)) files.push_back(f);
  }
  std::sort(files.begin(), files.end());

  Project project;
  project.mods.resize(files.size());
  parallel_for(files.size(), threads, [&](std::size_t i) {
    // One parser per thread and grammar.
    thread_local std::unordered_map<const TSLanguage*, ts::ParserPtr> parsers;
    const TSLanguage* lang = language_for(files[i]);
    ts::ParserPtr& parser = parsers[lang];
    if (!parser) {
      parser.reset(ts_parser_new());
      ts_parser_set_language(parser.get(), lang);
    }
    ModuleInfo& m = project.mods[i];
    m.path = files[i].generic_string();
    bool readable = true;
    const std::string src = read_file(root / files[i], &readable);
    m.unreadable = !readable;
    m.lines = static_cast<std::size_t>(std::count(src.begin(), src.end(), '\n'));
    ts::TreePtr tree(ts_parser_parse_string(parser.get(), nullptr, src.data(), static_cast<uint32_t>(src.size())));
    const TSNode rootn = ts_tree_root_node(tree.get());
    m.syntax_error = ts_node_has_error(rootn);
    Summarizer(m, src).run(rootn);
    {  // test files count separately (attrs.referenced_by_tests)
      static const std::unordered_set<std::string_view> names = {
          "identifier", "property_identifier", "shorthand_property_identifier", "private_property_identifier",
          "shorthand_property_identifier_pattern", "type_identifier"};
      static const std::unordered_set<std::string_view> strings = {"string_fragment"};
      static const frontends::DefFields defs = {
          {"function_declaration", "name"}, {"generator_function_declaration", "name"},
          {"class_declaration", "name"},    {"abstract_class_declaration", "name"},
          {"method_definition", "name"},    {"function_expression", "name"},
          {"class", "name"},                {"variable_declarator", "name"}};
      m.test_file = is_test_code(m.path);
      frontends::count_name_uses(rootn, src, names, strings, defs, m.names);
    }
  });
  project.index();

  std::vector<std::vector<EdgeOut>> edges(project.mods.size());
  parallel_for(project.mods.size(), threads,
               [&](std::size_t i) { edges[i] = Linker(project, static_cast<int>(i)).run(); });

  frontends::NameUses uses, test_uses;
  for (auto& m : project.mods) {
    for (const auto& [name, n] : m.names) (m.test_file ? test_uses : uses)[name] += n;
    m.names = {};
  }
  {
    std::vector<std::string> names;
    for (const auto& m : project.mods) for (std::size_t d = 1; d < m.defs.size(); ++d) names.push_back(m.defs[d].name);
    frontends::finalize_name_uses(uses, names);
    frontends::finalize_name_uses(test_uses, std::move(names));
  }

  Graph g;
  g.source = root.string();
  for (std::size_t mi = 0; mi < project.mods.size(); ++mi) {
    const ModuleInfo& m = project.mods[mi];
    for (std::size_t d = 0; d < m.defs.size(); ++d) {
      const Def& df = m.defs[d];
      if (df.anonymous) continue;
      Node n;
      n.id = project.id({static_cast<int>(mi), static_cast<int>(d)});
      n.kind = d == 0 ? NodeKind::Module : df.kind == DefKind::Class ? NodeKind::DataType : NodeKind::Function;
      n.name = d == 0 ? fs::path(m.path).filename().string() : df.name;
      n.loc = SourceLoc{m.path, df.line, df.end_line, std::nullopt};
      n.frontend = "js";
      if (!df.accessor.empty()) n.attrs = {{"accessor", df.accessor}};
      if (d > 0 && df.kind == DefKind::Class) {  // fields, for the same-entity analysis
        std::vector<std::string> fields;
        for (const auto& [name, _] : df.attr_values) {
          if (!df.children.count(name)) fields.push_back(name);
        }
        std::sort(fields.begin(), fields.end());
        if (fields.size() >= 2) n.attrs["fields"] = fields;
      }
      if (d > 0) {
        // For the unused-code analysis (docs/frontends.md). Local: not exported from its file
        // (top level), inside a function, or a #private member.
        const bool override_of_outside = m.defs[std::size_t(df.parent)].kind == DefKind::Class &&
                                         project.has_outside_base({static_cast<int>(mi), df.parent});
        // `[kX]() {}`: the key constant appears at every use of the symbol, and in the definition itself.
        if (override_of_outside || df.name.starts_with("[") || frontends::name_used(uses, df.name)) n.attrs["referenced"] = true;
        else if (frontends::name_used(test_uses, df.name)) n.attrs["referenced_by_tests"] = true;
        const Def& parent = m.defs[std::size_t(df.parent)];
        bool exported = false;
        for (const auto& [_, e] : m.exports) exported = exported || (e.kind == Export::Kind::Local && e.name == df.name);
        const bool local = (df.parent == 0 && !exported) || parent.kind == DefKind::Function || df.name.starts_with("#");
        if (local) n.attrs["local"] = true;
      }
      g.add_node(std::move(n));
    }
  }
  frontends::UnresolvedCalls unresolved;
  for (std::size_t mi = 0; mi < project.mods.size(); ++mi) {
    for (EdgeOut& eo : edges[mi]) {
      if (eo.new_node) g.add_node(std::move(*eo.new_node));
      if (eo.attrs.contains("__unresolved")) {
        unresolved.take(eo.from, std::move(eo.attrs["__unresolved"]));
        continue;
      }
      const auto from = g.find(eo.from), to = g.find(eo.to);
      if (!from || !to) continue;
      Edge e;
      e.from = *from;
      e.to = *to;
      e.kind = eo.kind;
      e.confidence = eo.confidence;
      e.frontend = "js";
      if (eo.line) e.loc = SourceLoc{project.mods[mi].path, eo.line, 0, std::nullopt};
      e.attrs = std::move(eo.attrs);
      g.add_edge(std::move(e));
    }
  }
  unresolved.apply(g);
  if (stats) {
    stats->files = project.mods.size();
    for (const auto& m : project.mods) {
      stats->lines += m.lines;
      stats->files_with_syntax_errors += m.syntax_error ? 1 : 0;
      if (m.unreadable) stats->unreadable.push_back(m.path);
    }
  }
  return g;
}

}  // namespace optum
