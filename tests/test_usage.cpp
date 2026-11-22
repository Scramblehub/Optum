#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <random>

#include "optum/ir.hpp"
#include "optum/usage.hpp"

using namespace optum;
using json = nlohmann::json;
using ojson = nlohmann::ordered_json;
namespace fs = std::filesystem;

namespace {

// Its own folder per test: ctest runs each test case in its own process, in parallel, so the name
// can't come from an unseeded rand() (every process would get the same one).
struct TempDir {
  fs::path path;
  explicit TempDir(const std::string& name) {
    std::random_device rd;
    path = fs::temp_directory_path() / ("optum_usage_" + name + "_" + std::to_string(rd()) + std::to_string(rd()));
    fs::create_directories(path);
  }
  ~TempDir() { fs::remove_all(path); }
};

void write(const fs::path& p, const json& j) { std::ofstream(p) << j.dump(); }

// A CRM offering three kinds of record; the description lists paths without the /crm base.
json crm_description() {
  return json::parse(R"({"source": "test description",
    "operations": [{"method": "GET", "path": "/api/Contact"}, {"method": "POST", "path": "/api/Contact"},
                   {"method": "GET", "path": "/api/Contact/{}"}, {"method": "GET", "path": "/api/Lead"},
                   {"method": "GET", "path": "/api/Deal"}],
    "resources": {"Contact": {"fields": ["firstName", "lastName", "emailAddress", "phone", "loyaltyTier"]},
                  "Lead": {"fields": ["name"]}, "Deal": {"fields": ["amount"]}}})");
}

ojson crm_spec() {
  return ojson::parse(R"({"operations": {
    "GET /crm/api/Contact": {"calls": 40, "query": ["where[0][value]", "maxSize"], "request_fields": {}},
    "POST /crm/api/Contact": {"calls": 10, "query": [], "request_fields": {"firstName": ["string"], "emailAddress": ["string"],
                                                                          "billing.city": ["string"]}},
    "POST /crm/api/Admin/rebuild": {"calls": 1, "query": [], "request_fields": {}}}})");
}

}  // namespace

TEST_CASE("usage: kinds of record, operations and fields used, against what the service offers", "[usage]") {
  TempDir d("used");
  write(d.path / "crm.json", crm_description());
  UsageInputs in;
  in.specs = {{"crm", crm_spec()}};
  in.contracts = d.path;
  const auto u = build_usage(in);
  REQUIRE(u["services"].size() == 1);
  const auto& s = u["services"][0];
  CHECK(s["kinds_of_record"]["offered"] == 3);
  CHECK(s["kinds_of_record"]["used"] == 1);
  CHECK(s["kinds_of_record"]["share"] == 33.3);
  CHECK(s["operations"]["used"] == 2);  // a recorded path matches a described one with the base in front
  CHECK(s["operations"]["offered"] == 5);
  const auto& contact = s["fields_by_kind"][0];
  CHECK(contact["kind"] == "Contact");
  CHECK(contact["fields_used"] == 2);  // firstName and emailAddress are sent; query keys aren't fields
  CHECK(contact["fields_offered"] == 5);
  CHECK(contact["sent_but_not_described"] == json::array({"billing"}));  // query keys are the API's own, not fields
  CHECK(s["calls"] == 51);
  CHECK(s["calls_outside_the_description"] == 1);  // the admin call its description doesn't list
}

TEST_CASE("usage: an RPC model's methods, and the least-used service first", "[usage]") {
  TempDir d("rpc");
  write(d.path / "crm.json", crm_description());
  write(d.path / "accounting.json", json::parse(R"({"operations": [
      {"method": "rpc", "path": "rpc res.partner.search"}, {"method": "rpc", "path": "rpc res.partner.create"},
      {"method": "rpc", "path": "rpc account.move.create"}, {"method": "rpc", "path": "rpc stock.move.create"}],
    "resources": {"res.partner": {"fields": ["name", "email"]}, "account.move": {"fields": ["ref"]},
                  "stock.move": {"fields": []}, "hr.employee": {"fields": []}, "mrp.production": {"fields": []},
                  "project.task": {"fields": []}, "crm.lead": {"fields": []}, "sale.order": {"fields": []}}})"));
  UsageInputs in;
  in.specs = {{"crm", crm_spec()},
              {"accounting", ojson::parse(R"({"operations": {"rpc res.partner.search": {"calls": 5, "query": [], "request_fields": {}}}})")}};
  in.contracts = d.path;
  const auto u = build_usage(in);
  CHECK(u["services"][0]["system"] == "accounting");  // 1 of 8 kinds: the least used, listed first
  CHECK(u["services"][0]["kinds_of_record"]["used_list"] == json::array({"res.partner"}));
  CHECK(u["services"][1]["system"] == "crm");
}

TEST_CASE("usage: only paid services are missing a description; the price comes with its basis", "[usage]") {
  TempDir d("paid");
  write(d.path / "crm.json", crm_description());
  UsageInputs in;
  in.specs = {{"crm", crm_spec()}, {"sheets", ojson::parse(R"({"operations": {}})")}, {"owned", ojson::parse(R"({"operations": {}})")}};
  in.contracts = d.path;
  in.deployment = json::parse(R"({"systems": {"crm": {"subscription": true, "monthly": 20, "price_basis": "illustrative"},
                                             "sheets": {"subscription": true}, "owned": {}}})");
  const auto u = build_usage(in);
  CHECK(u["without_a_description"] == json::array({"sheets"}));  // the company's own service isn't missing one
  CHECK(u["services"][0]["price"]["monthly"] == 20);
  CHECK(u["services"][0]["price"]["basis"] == "illustrative");
}

TEST_CASE("usage: a malformed description is refused", "[usage]") {
  TempDir d("malformed");
  write(d.path / "crm.json", json::parse(R"({"operations": "all of them"})"));
  UsageInputs in;
  in.specs = {{"crm", crm_spec()}};
  in.contracts = d.path;
  CHECK_THROWS_AS(build_usage(in), IrError);
}
