#include <catch2/catch_test_macros.hpp>

#include "optum/ir.hpp"
#include "optum/proposal.hpp"

using namespace optum;
using ojson = nlohmann::ordered_json;

namespace {

// A before model with what the proposal reads: systems, components and the simplicity figures.
ojson before_model() {
  return ojson::parse(R"({
    "window": ["2026-01-01T00:00:00Z", "2026-01-02T00:00:00Z"],
    "systems": [
      {"name": "crm", "replaceability": {"class": "essential"}},
      {"name": "sheets", "replaceability": {"class": "independently_removable"}},
      {"name": "forms", "replaceability": {"class": "independently_removable"}},
      {"name": "automation", "replaceability": {"class": "independently_removable"}}],
    "components": [
      {"id": "py:common", "replaceability": {"class": "not_a_component"}, "operations": []},
      {"id": "py:leads", "replaceability": {"class": "independently_removable"},
       "operations": [{"system": "forms"}, {"system": "crm"}, {"system": "sheets"}]},
      {"id": "py:vips", "replaceability": {"class": "independently_removable"}, "operations": [{"system": "sheets"}]},
      {"id": "py:crm_sync", "replaceability": {"class": "independently_removable"}, "operations": [{"system": "crm"}]}],
    "simplicity": {
      "services_paid_for": {"paid": [{"system": "crm", "used": true}, {"system": "sheets", "used": true},
                                     {"system": "forms", "used": false}],
                            "retired": [{"system": "automation", "since": "2025-12-01"}]},
      "lines_of_glue": {"value": 70, "components": [{"component": "py:leads", "lines": 40}, {"component": "py:vips", "lines": 30}]}}
  })");
}

ojson leads_plan() {
  return ojson::parse(R"({
    "target": "py:leads", "case": "forms records", "cases": 12, "cases_on_main_path": 12,
    "trigger": {"old": "a scheduler outside the code"},
    "steps": [
      {"n": 1, "system": "crm", "operation": "GET /Contact", "access": "read"},
      {"n": 2, "system": "crm", "operation": "POST /Contact", "access": "write", "only_if": {"step": 1, "found": "nothing"},
       "fields": [{"path": "body.email", "source": {"kind": "copy", "from": "record.email"}},
                  {"path": "body.note", "source": {"kind": "template", "template": "heard via {record.source}"}},
                  {"path": "headers.x-skip", "source": {"kind": "constant", "value": "true"}}]},
      {"n": 3, "system": "sheets", "operation": "POST /tables/Leads/records", "access": "write",
       "fields": [{"path": "body.records[0].fields.email", "source": {"kind": "copy", "from": "record.email"}},
                  {"path": "body.records[0].fields.response_id", "source": {"kind": "copy", "from": "record.Id"}},
                  {"path": "path.p1", "source": {"kind": "constant", "value": "doc1"}}]}],
    "standards": [], "questions": [{"about": "trigger", "question": "how should it start?"}]
  })");
}

ProposalInputs base() {
  ProposalInputs in;
  in.stage = "stage 2";
  in.before = before_model();
  in.plans = {leads_plan()};
  in.retire = {"sheets", "forms"};
  return in;
}

bool has_warning(const ojson& p, const std::string& part) {
  for (const auto& w : p["warnings"])
    if (w.get<std::string>().find(part) != std::string::npos) return true;
  return false;
}

const ojson* number(const ojson& p, const std::string& figure) {
  for (const auto& n : p["numbers"])
    if (n["figure"] == figure) return &n;
  return nullptr;
}

}  // namespace

TEST_CASE("proposal: a plan step on a retired system moves into the service", "[proposal]") {
  const auto p = build_proposal(base());
  const auto& today = p["today"]["flows"][0]["steps"];
  const auto& proposed = p["proposed"]["flows"][0]["steps"];
  REQUIRE(today.size() == 3);
  CHECK(today[2]["system"] == "sheets");
  CHECK(proposed[2]["system"] == "service for py:leads");
  CHECK(proposed[2]["was"] == "sheets");
  CHECK(proposed[1]["only_if"]["step"] == 1);  // the branch carries through
  CHECK(proposed[0]["system"] == "crm");       // a kept system stays where it is
  CHECK(p["proposed"]["services"][0]["uses"] == ojson::array({"crm"}));
}

TEST_CASE("proposal: glue left in place on a retired system is a warning; naming its replacement clears it",
          "[proposal]") {
  auto in = base();
  CHECK(has_warning(build_proposal(in), "py:vips still uses sheets"));
  in.hand_built = {{"lists service", {"py:vips"}}};
  const auto p = build_proposal(in);
  CHECK_FALSE(has_warning(p, "py:vips still uses"));
  CHECK_FALSE(has_warning(p, "py:crm_sync"));  // it uses only a kept system
}

TEST_CASE("proposal: without an after model the numbers are projected from the plans and retirements", "[proposal]") {
  auto in = base();
  in.hand_built = {{"lists service", {"py:vips"}}};
  const auto p = build_proposal(in);
  const auto* paid = number(p, "services paid for");
  REQUIRE(paid);
  CHECK((*paid)["today"] == 3);
  CHECK((*paid)["proposed"] == 1);  // sheets and forms retired; automation was retired earlier
  CHECK((*paid)["change"] == -2);
  CHECK((*paid)["basis"].get<std::string>().rfind("projected", 0) == 0);
  const auto* lines = number(p, "lines of glue");
  REQUIRE(lines);
  CHECK((*lines)["proposed"] == 0);  // both glue components replaced: 70 - 40 - 30
  CHECK(has_warning(p, "has no replay"));
}

TEST_CASE("proposal: systems retired earlier stay retired, not kept", "[proposal]") {
  const auto p = build_proposal(base());
  for (const auto& s : p["proposed"]["systems"]) {
    if (s["name"] == "automation") CHECK(s["status"].get<std::string>().rfind("retired earlier", 0) == 0);
    if (s["name"] == "sheets") CHECK(s["status"] == "retired");
    if (s["name"] == "crm") CHECK(s["status"] == "kept");
  }
}

TEST_CASE("proposal: replay verdicts, holdings and the cost case carry their basis", "[proposal]") {
  auto in = base();
  in.replays = {ojson::parse(R"({"target": "py:leads", "case": "forms records",
                                 "summary": {"cases": 12, "equivalent": 12, "differs": 0, "not_covered": 0, "coverage": 100.0}})")};
  in.link_before = ojson::parse(R"({"by_tool": {"a": {}, "b": {}, "c": {}}, "places": {"max": 3, "in_more_than_one": 9}})");
  in.link_after = ojson::parse(R"({"by_tool": {"a": {}, "b": {}}, "places": {"max": 2, "in_more_than_one": 9}})");
  in.cost = ojson::parse(R"({"currency": "GBP", "monthly": {"owning": 30.0, "saas": 60.0},
                             "decision": "replace", "break_even_months": 4.0, "firmness": "illustrative: made-up bills"})");
  const auto p = build_proposal(in);
  CHECK(p["agreement"][0]["equivalent"] == 12);
  CHECK(p["agreement"][0]["basis"] == "replayed");
  CHECK_FALSE(has_warning(p, "has no replay"));
  CHECK((*number(p, "most places one person is kept"))["change"] == -1);
  CHECK((*number(p, "most places one person is kept"))["basis"] == "measured (holdings)");
  CHECK((*number(p, "cost a month"))["basis"] == "illustrative");
}

TEST_CASE("proposal: inputs that aren't what they claim are refused", "[proposal]") {
  auto in = base();
  in.before = ojson::object();
  CHECK_THROWS_AS(build_proposal(in), IrError);
  in = base();
  in.plans = {ojson::object()};
  CHECK_THROWS_AS(build_proposal(in), IrError);
  in = base();
  in.hand_built = {{"x", {"py:nope"}}};
  CHECK(has_warning(build_proposal(in), "py:nope, which the before model doesn't have"));
}

TEST_CASE("proposal data: a pure copy on a retired system becomes a reference; a kept system's copy stays",
          "[proposal]") {
  const auto p = build_proposal(base());
  const auto& recs = p["data"]["records_made"];
  REQUIRE(recs.size() == 2);
  CHECK(recs[0]["record"] == "Contact");
  CHECK(recs[0]["class"] == "derived from the case record");  // a copy and a template; path and headers don't count
  CHECK(recs[0]["proposal"].get<std::string>().find("stays there") != std::string::npos);
  CHECK(recs[1]["record"] == "Leads");
  CHECK(recs[1]["class"] == "a pure copy of the case record");
  CHECK(recs[1]["fields"]["copied"].size() == 2);
  CHECK(recs[1]["proposal"].get<std::string>().rfind("keep a reference", 0) == 0);
  bool delta = false;
  for (const auto& d : p["deltas"]) delta |= d["kind"] == "copy becomes a reference";
  CHECK(delta);
}

TEST_CASE("proposal data: regulated records are never merged, and unexplained values are a record's own",
          "[proposal]") {
  auto in = base();
  in.plans = {ojson::parse(R"({"target": "n8n:invoices", "case": "shop orders", "cases": 5, "cases_on_main_path": 5,
    "steps": [
      {"n": 1, "system": "sheets", "operation": "rpc account.move.create", "access": "write",
       "fields": [{"path": "args.ref", "source": {"kind": "copy", "from": "record.id"}}]},
      {"n": 2, "system": "crm", "operation": "POST /notes", "access": "write",
       "fields": [{"path": "body.text", "source": {"kind": "unknown"}}]},
      {"n": 3, "system": "crm", "operation": "PUT /orders/{}", "access": "write",
       "fields": [{"path": "body.status", "source": {"kind": "constant", "value": "done"}}]}],
    "standards": [], "questions": []})")};
  in.deployment = nlohmann::json::parse(R"({"systems": {"sheets": {"regulated": ["account.move"]}}})");
  const auto p = build_proposal(in);
  const auto& recs = p["data"]["records_made"];
  REQUIRE(recs.size() == 2);  // the update (PUT) changes the case's own state: not a copy
  CHECK(recs[0]["regulated"] == true);
  CHECK(recs[0]["proposal"].get<std::string>().rfind("regulated", 0) == 0);  // even on a retired system
  CHECK(recs[1]["class"] == "holds data of its own");
  for (const auto& d : p["deltas"]) CHECK(d["kind"] != "copy becomes a reference");
}

TEST_CASE("proposal data: the systems that hold the same people, from optum link's clusters", "[proposal]") {
  auto in = base();
  in.link_before = ojson::parse(R"({"by_tool": {}, "places": {}, "clusters": [
    {"records": [{"tool": "crm", "id": 1}, {"tool": "shop", "id": 2}, {"tool": "sheets", "id": 3}]},
    {"records": [{"tool": "crm", "id": 4}, {"tool": "shop", "id": 5}]}]})");
  const auto p = build_proposal(in);
  const auto& pairs = p["data"]["same_people_before"];
  REQUIRE(pairs.size() == 3);
  CHECK(pairs[0]["systems"] == ojson::array({"crm", "shop"}));
  CHECK(pairs[0]["people"] == 2);
}

namespace {
const ojson* optimization(const ojson& p, const std::string& kind) {
  for (const auto& o : p["optimizations"])
    if (o["kind"] == kind) return &o;
  return nullptr;
}
}  // namespace

TEST_CASE("proposal optimizations: a poll, a search-then-create, and every one marked unrehearsed", "[proposal]") {
  auto in = base();
  in.plans[0]["trigger"]["observed_poll"] = ojson::parse(R"({"system": "forms", "operation": "GET /records", "reads": 4,
                                                            "median_gap_seconds": 225.0})");
  const auto p = build_proposal(in);
  const auto* poll = optimization(p, "start on the event, not a poll");
  REQUIRE(poll);
  CHECK((*poll)["evidence"].get<std::string>().find("225") != std::string::npos);
  const auto* combine = optimization(p, "combine search and create");
  REQUIRE(combine);
  CHECK((*combine)["needs"].get<std::string>().find("upsert") != std::string::npos);
  for (const auto& o : p["optimizations"]) CHECK(o["status"].get<std::string>().rfind("not rehearsed", 0) == 0);
  CHECK_FALSE(optimization(p, "a read nothing uses"));  // step 1 is what step 2 branches on
  // And none of it is in the proposed layout: like-for-like stays the default.
  CHECK(p["proposed"]["flows"][0]["steps"].size() == 3);
}

TEST_CASE("proposal optimizations: a read nothing uses is a question, never dropped outright", "[proposal]") {
  auto in = base();
  in.plans = {ojson::parse(R"({"target": "n8n:invoices", "case": "orders", "cases": 9, "cases_on_main_path": 9,
    "trigger": {"old": "schedule", "suggestion": "run on the payment event", "follows_in": 9},
    "steps": [
      {"n": 1, "system": "crm", "operation": "rpc move.search_count", "access": "read"},
      {"n": 2, "system": "crm", "operation": "rpc partner.search", "access": "read"},
      {"n": 3, "system": "crm", "operation": "rpc move.create", "access": "write",
       "fields": [{"path": "args.partner", "source": {"kind": "lookup", "from": "step2.result[0]"}}]}],
    "standards": [], "questions": []})")};
  const auto p = build_proposal(in);
  std::vector<std::string> unused;
  for (const auto& o : p["optimizations"])
    if (o["kind"] == "a read nothing uses") unused.push_back(o["evidence"].get<std::string>());
  REQUIRE(unused.size() == 1);  // step 2's result is looked up by step 3
  CHECK(unused[0].rfind("step 1", 0) == 0);
  CHECK((*optimization(p, "a read nothing uses"))["status"] == "a question first");
  CHECK(optimization(p, "start on the event, not a schedule"));
}

TEST_CASE("proposal optimizations: the same work twice is a duplicate; a split of the work isn't", "[proposal]") {
  auto in = base();
  in.before["capabilities"] = ojson::parse(R"([
    {"name": "billing", "implementations": [{"component": "n8n:flow", "covers": ["creates invoice"]},
                                            {"component": "py:script", "covers": ["creates invoice"]}]},
    {"name": "lifecycle", "implementations": [{"component": "js:hook", "covers": ["sets processing"]},
                                              {"component": "n8n:flow", "covers": ["sets completed"]}]}])");
  const auto p = build_proposal(in);
  std::vector<std::string> dups;
  for (const auto& o : p["optimizations"])
    if (o["kind"] == "the same work, done more than once") dups.push_back(o["evidence"].get<std::string>());
  REQUIRE(dups.size() == 1);
  CHECK(dups[0].find("billing") != std::string::npos);
  CHECK(dups[0].find("lifecycle") == std::string::npos);
}

TEST_CASE("proposal optimizations: a read with the same key as a later write is a guard, not waste", "[proposal]") {
  auto in = base();
  in.plans = {ojson::parse(R"({"target": "n8n:invoices", "case": "orders", "cases": 9, "cases_on_main_path": 9,
    "steps": [
      {"n": 1, "system": "acc", "operation": "rpc move.search_count", "access": "read",
       "fields": [{"path": "args.ref", "source": {"kind": "template", "from": "order.id", "text": "order {order.id}"}}]},
      {"n": 2, "system": "acc", "operation": "rpc move.create", "access": "write",
       "fields": [{"path": "args.ref", "source": {"kind": "template", "from": "order.id", "text": "order {order.id}"}}]}],
    "standards": [], "questions": []})")};
  const auto p = build_proposal(in);
  for (const auto& o : p["optimizations"]) CHECK(o["kind"] != "a read nothing uses");
}

TEST_CASE("optimizations: reading the same system isn't the same work; each finding has a subject", "[proposal]") {
  const auto model = nlohmann::ordered_json::parse(R"({"capabilities": [
      {"name": "reporting", "implementations": [{"component": "py:a", "covers": ["reads shop"]},
                                                {"component": "py:b", "covers": ["reads shop"]}]},
      {"name": "billing", "implementations": [{"component": "py:d", "covers": ["creates invoice"]},
                                              {"component": "py:c", "covers": ["creates invoice"]}]}]})");
  const auto found = optum::find_optimizations({}, model);
  REQUIRE(found.size() == 1);
  CHECK(found[0]["kind"] == "the same work, done more than once");
  CHECK(found[0]["subject"] == "py:c and py:d");
}
