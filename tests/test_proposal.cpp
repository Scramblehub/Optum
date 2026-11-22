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
      {"n": 2, "system": "crm", "operation": "POST /Contact", "access": "write", "only_if": {"step": 1, "found": "nothing"}},
      {"n": 3, "system": "sheets", "operation": "POST /tables/Leads/records", "access": "write"}],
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
