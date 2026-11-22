// The simplicity figures (docs/simplicity.md) on small hand-made recordings and deployments.
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

#include "optum/ir.hpp"
#include "optum/simplicity.hpp"

using namespace optum;
namespace fs = std::filesystem;
using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

namespace {

fs::path fresh_dir(const char* name) {
  const fs::path d = fs::temp_directory_path() / (std::string("optum_simplicity_") + name);
  fs::remove_all(d);
  fs::create_directories(d);
  return d;
}

void write(const fs::path& p, const std::string& text) {
  fs::create_directories(p.parent_path());
  std::ofstream(p) << text;
}

void write_records(const fs::path& p, const std::vector<json>& records) {
  std::string text;
  for (const auto& r : records) text += r.dump() + "\n";
  write(p, text);
}

json rec(const std::string& tool, const std::string& method, const std::string& path, const json& req, const json& resp,
         const std::string& client = "company", int status = 200, const std::string& personal = "pseudonymised:k1") {
  json r = {{"recording_version", "0.1"}, {"tool", tool}, {"started", "2026-11-20T10:00:00Z"}, {"method", method},
            {"path", path}, {"query", json::object()}, {"request", {{"headers", json::object()}, {"body", req}}},
            {"response", {{"status", status}, {"headers", json::object()}, {"body", resp}}}, {"client", client}};
  if (!personal.empty()) r["personal"] = personal;
  return r;
}

ojson op(const std::string& system, const std::string& access, std::vector<std::string> evidence, long long calls = 1) {
  return {{"system", system}, {"operation", "x"}, {"access", access}, {"calls_seen", calls}, {"evidence", evidence}};
}

ojson comp(const std::string& id, const std::string& trigger, ojson ops, std::vector<std::string> dependents = {}) {
  return {{"id", id}, {"frontend", "python"}, {"trigger", trigger}, {"dependents", dependents}, {"operations", ops}};
}

ojson figure(const ojson& s, const std::string& name) {
  for (const auto& f : s["figures"]) {
    if (f["name"] == name) return f;
  }
  FAIL("no figure " << name);
  return {};
}

const std::string kOutside = "not in the code (started by a person or a scheduler outside it)";

}  // namespace

TEST_CASE("count_lines: code only, without blank lines, comments or docstrings", "[simplicity]") {
  const fs::path d = fresh_dir("lines");
  write(d / "a.py",
        "#!/usr/bin/env python3\n"
        "\"\"\"Module docstring,\n"
        "two lines.\"\"\"\n"
        "\n"
        "import os  # a trailing comment leaves the line code\n"
        "\n"
        "def f():\n"
        "    '''One-line docstring.'''\n"
        "    text = \"\"\"a string that is code,\n"
        "# not a comment inside it\n"
        "\"\"\"\n"
        "    return text\n");
  const LineCount py = count_lines(d / "a.py");
  CHECK(py.language == "python");
  CHECK(py.code == 6);  // import, def, text = ..., its two continuation lines, return
  CHECK(py.comment == 4);
  CHECK(py.blank == 2);

  write(d / "b.js",
        "// a comment\n"
        "/* a block\n"
        "   still the block */\n"
        "const x = 1  // code\n"
        "/* one line */ const y = 2\n"
        "\n"
        "function f () { /* opens\n"
        "   inside */ return x + y }\n");
  const LineCount js = count_lines(d / "b.js");
  CHECK(js.language == "c-like");
  CHECK(js.code == 4);  // const x, const y, function f, the line after the block closes
  CHECK(js.comment == 3);
  CHECK(js.blank == 1);
}

TEST_CASE("services paid for: declared subscriptions, used or not in the window", "[simplicity]") {
  const fs::path d = fresh_dir("services");
  write(d / "deployment.json", json{{"systems",
                                     {{"shop", {{"subscription", true}, {"hosts", {"shop:1"}}}},
                                      {"forms", {{"subscription", true}}},    // no recordings at all
                                      {"sheets", {{"subscription", true}}},   // only the harness called it
                                      {"automation", {{"subscription", true}}},  // called nothing, but called others
                                      {"chat", {{"subscription", true}, {"retired", "2026-11-01"}}},  // retired, still called
                                      {"hooks", {{"hosts", {"hooks:1"}}}}}}}  // the company's own: not paid
                                   .dump());
  json harness_call = rec("sheets", "GET", "/rows", nullptr, json::array());
  harness_call["harness"] = "testco";
  write_records(d / "rec" / "shop.jsonl", {rec("shop", "GET", "/orders", nullptr, json::array(), "driver"),
                                           rec("shop", "PUT", "/orders/1", json::object(), json::object(), "automation")});
  write_records(d / "rec" / "sheets.jsonl", {harness_call});
  write_records(d / "rec" / "chat.jsonl", {rec("chat", "POST", "/msg", json::object(), json::object())});
  write_records(d / "rec" / "owned.jsonl", {rec("owned", "POST", "/events", json::object(), json::object(), "driver")});

  SimplicityInputs in;
  in.deployment = d / "deployment.json";
  in.recordings = d / "rec";
  const ojson s = build_simplicity(in);
  const auto& sp = s["services_paid_for"];
  CHECK(figure(s, "services paid for")["value"] == 4);  // shop, forms, sheets, automation: not chat (retired), not hooks
  CHECK(figure(s, "services paid for")["evidence"] == ojson::array({"declared"}));
  CHECK(figure(s, "services paid for but unused")["value"] == 2);
  std::map<std::string, std::string> unused;
  for (const auto& u : sp["paid_but_unused"]) unused[u["system"].get<std::string>()] = u["why"].get<std::string>();
  REQUIRE(unused.size() == 2);
  CHECK(unused["forms"].find("no recorded calls") != std::string::npos);
  CHECK(unused["sheets"].find("only Optum's own harness") != std::string::npos);
  for (const auto& p : sp["paid"]) {
    if (p["system"] == "automation") CHECK((p["used"] == true && p["calls"] == 0 && p["calls_made"] == 1));
  }
  REQUIRE(sp["retired"].size() == 1);
  CHECK(sp["retired"][0]["since"] == "2026-11-01");
  CHECK(sp["retired"][0].contains("warning"));
  REQUIRE(sp["used_but_not_declared"].size() == 1);
  CHECK(sp["used_but_not_declared"][0]["system"] == "owned");

  SECTION("a deployment that declares none says so, rather than 0") {
    write(d / "none.json", json{{"systems", {{"shop", {{"hosts", {"shop:1"}}}}}}}.dump());
    in.deployment = d / "none.json";
    const ojson s2 = build_simplicity(in);
    CHECK(figure(s2, "services paid for")["value"].is_null());
    CHECK(s2["services_paid_for"].contains("note"));
  }
  SECTION("malformed declarations are refused") {
    write(d / "bad.json", json{{"systems", {{"shop", {{"subscription", "yes"}}}}}}.dump());
    in.deployment = d / "bad.json";
    CHECK_THROWS_AS(build_simplicity(in), IrError);
    write(d / "bad2.json", json{{"systems", {{"shop", {{"retired", "last year"}}}}}}.dump());
    in.deployment = d / "bad2.json";
    CHECK_THROWS_AS(build_simplicity(in), IrError);
  }
}

TEST_CASE("places a customer is kept: people followed by their email token, only in email fields", "[simplicity]") {
  const fs::path d = fresh_dir("people");
  write(d / "deployment.json", json{{"systems", {{"shop", json::object()}, {"crm", json::object()}}}}.dump());
  const std::string ann = "pii_aaaa@pseudonym.invalid", bob = "pii_bbbb@pseudonym.invalid", cat = "pii_cccc@pseudonym.invalid";
  write_records(d / "rec" / "shop.jsonl",
                {// the shop answers with two customers (in a nested field, one of them upper case)
                 rec("shop", "GET", "/customers", nullptr,
                     json::array({{{"billing", {{"email", ann}}}}, {{"billing", {{"email", "PII_BBBB@pseudonym.invalid"}}}}})),
                 // a failed call shows nothing kept
                 rec("shop", "GET", "/customers/9", nullptr, {{"email", cat}}, "company", 404),
                 // recorded with no key: withheld, unobservable
                 rec("shop", "GET", "/customers", nullptr, json::array({{{"email", "[personal]"}}, {{"email", "[personal]"}}}),
                     "company", 200, "withheld"),
                 // a value that isn't an email, in an email field; an email in a field that isn't one
                 rec("shop", "GET", "/settings", nullptr, {{"email", "n/a"}, {"note", cat}, {"emailMessageMaxSize", cat}})});
  write_records(d / "rec" / "crm.jsonl",
                {// a search: the person may not be there
                 rec("crm", "GET", "/Contact", nullptr, json::array()),
                 // created in the CRM: kept
                 rec("crm", "POST", "/Contact", {{"emailAddress", ann}}, {{"id", "c1"}}),
                 // a JSON-RPC search with the email in its domain: a lookup, not counted
                 rec("crm", "POST", "/jsonrpc",
                     {{"params", {{"service", "object"}, {"args", {"db", 2, "pw", "res.partner", "search", {{{"email", "=", cat}}}}}}}},
                     {{"result", json::array()}}),
                 // the same JSON-RPC create: counted
                 rec("crm", "POST", "/jsonrpc",
                     {{"params", {{"service", "object"}, {"args", {"db", 2, "pw", "res.partner", "create", {{{"email", bob}}}}}}}},
                     {{"result", 7}}),
                 // a value recorded before pseudonymisation: another identity space, not linkable
                 rec("crm", "GET", "/Contact/2", nullptr, {{"emailAddress", "dan@example.com"}}, "company", 200, "")});

  SimplicityInputs in;
  in.deployment = d / "deployment.json";
  in.recordings = d / "rec";
  const ojson s = build_simplicity(in);
  const auto& k = s["places_a_customer_is_kept"];
  CHECK(k["identity"] == "pseudonymised:k1");
  CHECK(k["people"] == 2);  // ann and bob; cat was only searched for, failed or in non-email fields
  CHECK(k["by_system"] == ojson{{"crm", 2}, {"shop", 2}});
  CHECK(k["people_by_systems"] == ojson{{"2", 2}});
  CHECK(k["median"] == 2);
  CHECK(k["max"] == 2);
  CHECK(k["kept_in_more_than_one"] == 2);
  REQUIRE(k["overlap"].size() == 1);
  CHECK(k["overlap"][0]["people"] == 2);
  CHECK(k["withheld"]["values"] == 2);
  CHECK(k["withheld"]["by_system"]["shop"] == 2);
  REQUIRE(k["not_linkable"].size() == 1);
  CHECK(k["not_linkable"][0]["identity"] == "unmarked");
  CHECK(k["not_linkable"][0]["people"] == 1);
  CHECK(figure(s, "places a customer is kept (median)")["evidence"] == ojson::array({"observed"}));
  CHECK(figure(s, "systems keeping customers")["value"] == 2);

  SECTION("an odd number of people: the median is the middle one") {
    write_records(d / "rec" / "sheets.jsonl", {rec("sheets", "GET", "/rows", nullptr, {{"email", ann}}),
                                               rec("sheets", "POST", "/rows", {{"email", cat}}, json::object())});
    const ojson s2 = build_simplicity(in);
    const auto& k2 = s2["places_a_customer_is_kept"];
    CHECK(k2["people_by_systems"] == ojson{{"1", 1}, {"2", 1}, {"3", 1}});  // cat 1, bob 2, ann 3
    CHECK(k2["median"] == 2);
    CHECK(k2["max"] == 3);
    CHECK(k2["kept_in_more_than_one"] == 2);
  }
  SECTION("all withheld: nobody observable, and the figures say so") {
    fs::remove_all(d / "rec");
    write_records(d / "rec" / "shop.jsonl",
                  {rec("shop", "GET", "/customers", nullptr, json::array({{{"email", "[personal]"}}}), "company", 200, "withheld")});
    const ojson s3 = build_simplicity(in);
    CHECK(s3["places_a_customer_is_kept"]["people"] == 0);
    CHECK(s3["places_a_customer_is_kept"]["median"].is_null());
    CHECK(s3["places_a_customer_is_kept"]["withheld"]["values"] == 1);
  }
}

TEST_CASE("lines of glue and integrations: components that move data between systems", "[simplicity]") {
  const fs::path d = fresh_dir("glue");
  write(d / "deployment.json", json{{"systems", {{"shop", json::object()}, {"crm", json::object()}, {"hooks", json::object()},
                                                 {"automation", json::object()}, {"marketing", json::object()}}},
                                    {"runs", {{"hooks", {"js:hook.js"}}, {"automation", {"n8n:*"}}, {"company", {"py:*"}}}}}
                                   .dump());
  write(d / "code" / "sync.py", "# sync\nimport common\n\ndef run():\n    return 1\n");          // 3 lines
  write(d / "code" / "report.py", "import common\nprint(1)\n");                                // 2 lines
  write(d / "code" / "common.py", "\"\"\"Shared.\"\"\"\nX = 1\n");                             // 1 line
  write(d / "code" / "only_glue.py", "Y = 2\nZ = 3\n");                                        // 2 lines
  write(d / "code" / "hook.js", "// hook\nconst a = 1\nconst b = 2\n");                        // 2 lines
  write_records(d / "rec" / "hooks.jsonl", {rec("hooks", "POST", "/events", {{"type", "paid"}}, nullptr, "driver")});
  write_records(d / "rec" / "shop.jsonl", {rec("shop", "GET", "/orders", nullptr, json::array())});

  SimplicityInputs in;
  in.deployment = d / "deployment.json";
  in.recordings = d / "rec";
  in.components = ojson::array({
      comp("py:sync", kOutside, {op("shop", "read", {"recorded", "static"}), op("crm", "write", {"recorded", "static"})}),
      comp("py:report", kOutside, {op("shop", "read", {"recorded", "static"})}),
      comp("py:common", kOutside, ojson::array(), {"py:report", "py:sync"}),     // also used by the report: not counted
      comp("py:only_glue", kOutside, ojson::array(), {"py:sync"}),             // used only by glue: counted
      comp("js:hook.js", kOutside, {op("shop", "write", {"recorded", "static"})}),  // sent data at hooks (recorded)
      comp("n8n:cart", "webhook", {op("marketing", "write", {"static"})}),     // a webhook flow that never ran
  });
  in.files = {{"py:sync", {d / "code" / "sync.py"}},           {"py:report", {d / "code" / "report.py"}},
              {"py:common", {d / "code" / "common.py"}},       {"py:only_glue", {d / "code" / "only_glue.py"}},
              {"js:hook.js", {d / "code" / "hook.js"}},        {"n8n:cart", {d / "code" / "cart.json"}}};
  in.steps = {{"n8n:cart", 2}};
  const ojson s = build_simplicity(in);
  const auto& g = s["lines_of_glue"];
  CHECK(g["value"] == 3 + 2 + 2);  // sync, the hook, the code only glue uses
  CHECK(g["flow_nodes"] == 2);
  std::set<std::string> counted;
  for (const auto& c : g["components"]) counted.insert(c["component"].get<std::string>());
  CHECK(counted == std::set<std::string>{"py:sync", "js:hook.js", "py:only_glue"});
  REQUIRE(g["shared_code_not_counted"].size() == 1);
  CHECK(g["shared_code_not_counted"][0]["component"] == "py:common");
  REQUIRE(g["not_glue"].size() == 1);
  CHECK(g["not_glue"][0]["component"] == "py:report");
  CHECK(figure(s, "glue components")["value"] == 3);  // sync, the hook, the flow (shared code isn't a component)
  CHECK(figure(s, "lines of glue")["evidence"] == ojson::array({"declared", "observed", "static"}));  // the hook needed the runs

  SECTION("without inbound traffic, the hook calls one system and is not glue") {
    fs::remove(d / "rec" / "hooks.jsonl");
    const ojson s2 = build_simplicity(in);
    CHECK(s2["lines_of_glue"]["value"] == 3 + 2);
    CHECK(figure(s2, "lines of glue")["evidence"] == ojson::array({"static"}));
  }

  const auto& ig = s["integrations"];
  CHECK(ig["value"] == 4);  // sync-shop, sync-crm, report-shop, hook-shop; not the flow's (code only)
  REQUIRE(ig["static_only"].size() == 1);
  CHECK(ig["static_only"][0]["component"] == "n8n:cart");
  std::map<std::string, bool> paths;
  for (const auto& p : ig["data_paths"]["paths"]) paths[p["from"].get<std::string>() + ">" + p["to"].get<std::string>()] = p["observed"].get<bool>();
  CHECK(paths == std::map<std::string, bool>{{"shop>crm", true}, {"hooks>shop", true}, {"automation>marketing", false}});
  CHECK(figure(s, "system-to-system data paths")["value"] == 2);
}

TEST_CASE("compare: figures before and after, refused when they can't be set side by side", "[simplicity]") {
  auto model = [](const ojson& window, long long paid, long long people, long long withheld) {
    ojson m = {{"source", "code"}, {"window", window}};
    m["simplicity"] = {
        {"rules", kSimplicityRules},
        {"services_paid_for", {{"declared_systems", {"crm", "shop"}}}},
        {"places_a_customer_is_kept", {{"people", people}, {"email_values", people}, {"withheld", {{"values", withheld}}}}},
        {"figures", ojson::array({{{"name", "services paid for"}, {"value", paid}, {"unit", "systems"}, {"evidence", {"declared"}}},
                                  {{"name", "places a customer is kept (median)"}, {"value", 2.5}, {"unit", "systems per person"},
                                   {"evidence", {"observed"}}}})}};
    return m;
  };
  const ojson w1 = {"2026-11-01T00:00:00Z", "2026-11-08T00:00:00Z"}, w2 = {"2026-11-10T00:00:00Z", "2026-11-17T00:00:00Z"};
  const ojson before = model(w1, 6, 300, 0), after = model(w2, 5, 300, 0);
  const ojson c = compare_models(before, after);
  CHECK(c["comparable"] == true);
  CHECK(c["warnings"].empty());
  CHECK(c["figures"][0]["before"] == 6);
  CHECK(c["figures"][0]["after"] == 5);
  CHECK(c["figures"][0]["change"] == -1);
  CHECK(c["figures"][1]["change"] == 0);
  CHECK(comparison_markdown(c).find("| services paid for (systems) | 6 | 5 | -1 | declared |") != std::string::npos);

  SECTION("different rules, or recordings on one side only: refused") {
    ojson other = after;
    other["simplicity"]["rules"] = "0";
    CHECK(compare_models(before, other)["comparable"] == false);
    CHECK(compare_models(before, model(ojson::array({nullptr, nullptr}), 5, 0, 0))["comparable"] == false);
    CHECK(compare_models(before, ojson{{"source", "x"}})["comparable"] == false);
  }
  SECTION("people unobservable on one side only: refused") {
    const ojson blind = model(w2, 5, 0, 40);
    const ojson c2 = compare_models(before, blind);
    CHECK(c2["comparable"] == false);
    CHECK(c2["problems"][0].get<std::string>().find("withheld every email value") != std::string::npos);
  }
  SECTION("windows: the same, overlapping, or of very different lengths: warned") {
    CHECK(compare_models(before, model(w1, 5, 300, 0))["warnings"][0].get<std::string>().find("same recorded window") != std::string::npos);
    const ojson overlapping = model(ojson{"2026-11-07T00:00:00Z", "2026-11-14T00:00:00Z"}, 5, 300, 0);
    CHECK(compare_models(before, overlapping)["warnings"][0].get<std::string>().find("overlap") != std::string::npos);
    const ojson day = model(ojson{"2026-11-10T00:00:00Z", "2026-11-11T00:00:00Z"}, 5, 300, 0);
    const ojson c3 = compare_models(before, day);
    CHECK(c3["comparable"] == true);
    CHECK(c3["warnings"][0].get<std::string>().find("more than 2 times") != std::string::npos);
  }
  SECTION("people recorded under another identity on one side: warned, a lower bound") {
    ojson apart = after;
    apart["simplicity"]["places_a_customer_is_kept"]["identity"] = "pseudonymised:k1";
    apart["simplicity"]["places_a_customer_is_kept"]["not_linkable"] = {{{"identity", "unmarked"}, {"people", 100}}};
    const ojson c5 = compare_models(before, apart);
    CHECK(c5["comparable"] == true);
    REQUIRE(c5["warnings"].size() == 1);
    CHECK(c5["warnings"][0].get<std::string>().find("the after model leaves out 100 people") != std::string::npos);
  }
  SECTION("a system declared on one side only: warned") {
    ojson fewer = after;
    fewer["simplicity"]["services_paid_for"]["declared_systems"] = {"shop"};
    const ojson c4 = compare_models(before, fewer);
    CHECK(c4["warnings"][0].get<std::string>().find("before only: crm") != std::string::npos);
  }
}
