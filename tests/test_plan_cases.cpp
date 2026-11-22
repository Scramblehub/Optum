// optum plan-service for cases that aren't the model's workflow case (tests/fixtures/plan-cases):
// the case kind chosen by evidence, records from wrapped lists and {"id", "fields"} rows, ids under
// "Id", calls tied by a normalised email, and a search-then-create branch kept as one path.
#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <string>

#include "optum/plan.hpp"

namespace {

using ojson = nlohmann::ordered_json;
const std::string kFix = std::string(OPTUM_FIXTURES) + "/plan-cases";

optum::PlanInputs inputs(const std::string& target, const std::string& case_kind = "") {
  optum::PlanInputs in;
  std::ifstream m(kFix + "/model.json");
  in.model = ojson::parse(m);
  in.recordings = kFix + "/recordings";
  in.deployment = kFix + "/deployment.json";
  in.target = target;
  in.case_kind = case_kind;
  return in;
}

const ojson* field(const ojson& plan, const std::string& op, const std::string& path) {
  for (const auto& s : plan["steps"]) {
    if (s["operation"] != op) continue;
    for (const auto& f : s["fields"]) {
      if (f["path"] == path) return &f;
    }
  }
  return nullptr;
}

}  // namespace

TEST_CASE("plan cases: form responses are the case, by evidence, over the model's workflow case") {
  const ojson plan = optum::plan_service(inputs("py:leads_sync"));
  REQUIRE(plan["case"] == "forms records");
  REQUIRE(plan["case_choice"]["by"] == "evidence");
  REQUIRE(plan["case_choice"]["collection"] == "/api/v2/tables/{}/records");
  REQUIRE(plan["case_choice"]["id_field"] == "Id");  // ids under "Id", in a list wrapped under "list"
  REQUIRE(plan["cases"] == 5);
  REQUIRE(plan["cases_on_main_path"] == 5);
}

TEST_CASE("plan cases: the CRM calls are tied by the response's email, trimmed and lower-cased") {
  const ojson plan = optum::plan_service(inputs("py:leads_sync"));
  const ojson* q = field(plan, "GET /api/v1/Contact", "query.where[0].value");
  REQUIRE(q);
  REQUIRE((*q)["source"]["kind"] == "copy");
  REQUIRE((*q)["source"]["from"] == "record.email");
  REQUIRE((*q)["source"]["normalised"] == "trimmed and lower-cased");
  const ojson* id = field(plan, "POST /api/docs/{}/tables/Leads/records", "body.records[0].fields.response_id");
  REQUIRE(id);
  REQUIRE((*id)["source"]["from"] == "record.Id");
  REQUIRE((*id)["support"] == "5 of 5 records");
  REQUIRE(plan["calls_tied_to_cases_by"].contains("a value only that record has (trimmed and lower-cased)"));
}

TEST_CASE("plan cases: create only if the search finds none is one path with a decision") {
  const ojson plan = optum::plan_service(inputs("py:leads_sync"));
  REQUIRE(plan["steps"].size() == 3);
  const auto& create = plan["steps"][1];
  REQUIRE(create["operation"] == "POST /api/v1/Contact");
  REQUIRE(create["only_if"]["step"] == 1);
  REQUIRE(create["only_if"]["found"] == "nothing");
  REQUIRE(field(plan, "POST /api/v1/Contact", "body.firstName")->at("support") == "3 of 3 records");
  bool asked = false;
  for (const auto& q : plan["questions"]) {
    asked = asked || q["about"] == "path: GET /api/v1/Contact → POST /api/docs/{}/tables/Leads/records";
  }
  REQUIRE(asked);  // the branch is confirmed by a person, like any other path
}

TEST_CASE("plan cases: spreadsheet rows ({id, fields}) are records too") {
  const ojson plan = optum::plan_service(inputs("py:vip_mail"));
  REQUIRE(plan["case"] == "sheets VIPs");
  REQUIRE(plan["cases"] == 3);
  const ojson* to = field(plan, "POST /api/campaigns/vip/send", "body.to");
  REQUIRE(to);
  REQUIRE((*to)["source"]["from"] == "VIP.email");
}

TEST_CASE("plan cases: --case names the kind instead") {
  const ojson named = optum::plan_service(inputs("py:leads_sync", "forms records"));
  REQUIRE(named["case_choice"]["by"] == "named");
  REQUIRE(named["cases"] == 5);
  REQUIRE(optum::plan_service(inputs("py:leads_sync", "shop orders"))["cases"] == 0);
}
