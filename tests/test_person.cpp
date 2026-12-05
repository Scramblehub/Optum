#include <catch2/catch_test_macros.hpp>

#include <optional>

#include "optum/ir.hpp"
#include "optum/person.hpp"

using namespace optum;
using json = nlohmann::json;

namespace {

PersonInputs company() {
  PersonInputs in;
  in.email = " Ann@Example.org ";
  in.link.phone_country = "44";
  in.link.keys = {parse_link_key("invoices.partner_id=partners")};
  in.sources = {
      {"crm", json::parse(R"({"tool": "crm", "records": [
          {"id": "c1", "email": "ann@example.org", "phone": "07700 900001"},
          {"id": "c2", "emailAddress": "ANN@example.org"},
          {"id": "c3", "email": "bob@example.org", "phone": "+44 7700 900001"},
          {"id": "c4", "email": "zed@example.org"}]})")},
      {"partners", json::parse(R"({"tool": "partners", "records": [{"id": 7, "email": "ann@example.org", "name": "Ann"}]})")},
      {"invoices", json::parse(R"({"tool": "invoices", "records": [{"id": 70, "partner_id": 7, "total": 9.5},
                                                                  {"id": 71, "partner_id": 8, "total": 3}]})")},
      {"notes", json::parse(R"({"tool": "notes", "records": [{"id": "n1", "email": "ann@example.org"}]})")}};
  in.rules = json::parse(R"({"sources": {
      "crm": {"action": "delete"},
      "partners": {"action": "anonymise", "fields": ["name"], "why": "invoices point at it"},
      "invoices": {"action": "keep", "regulated": true, "keep_for": "6 years", "why": "tax law"}}})");
  return in;
}

std::optional<json> rec(const nlohmann::ordered_json& plan, const std::string& tool, const json& id) {
  for (const auto& r : plan["records"])
    if (r["tool"] == tool && r["id"] == id) return json::parse(r.dump());
  return std::nullopt;
}

}  // namespace

TEST_CASE("person: every record holding the identity, duplicates included; declared ids followed; shared keys asked",
          "[person]") {
  const auto res = build_person_request(company());
  const auto& p = res.plan;
  REQUIRE(p["records"].size() == 6);
  CHECK((*rec(p, "crm", "c1"))["action"] == "delete");
  CHECK((*rec(p, "crm", "c2"))["action"] == "delete");  // a duplicate contact in one tool: still theirs
  CHECK((*rec(p, "crm", "c3"))["action"] == "ask");     // shares only the phone: maybe a family member's
  CHECK((*rec(p, "invoices", 70))["action"] == "keep");
  CHECK((*rec(p, "invoices", 70))["found"].get<std::string>().find("declared id") != std::string::npos);
  CHECK(!rec(p, "invoices", 71));
  CHECK(!rec(p, "crm", "c4"));
  CHECK((*rec(p, "notes", "n1"))["action"] == "ask");  // no rule for the source
  // Anonymising the partner leaves the email: a warning.
  REQUIRE(p["warnings"].size() == 1);
  CHECK(p["warnings"][0].get<std::string>().find("email") != std::string::npos);
  // The plan carries no values; the export does, without the record to ask about.
  CHECK(p.dump().find("ann@example.org") == std::string::npos);
  CHECK(res.exported.dump().find("ann@example.org") != std::string::npos);
  CHECK(res.exported["records"].size() == 5);
  CHECK(res.exported["not_included"]["records"].size() == 1);
  CHECK(p["plan_id"].get<std::string>().size() == 16);
}

TEST_CASE("person: a regulated source is never deleted; no identity is refused", "[person]") {
  auto in = company();
  in.rules["sources"]["invoices"]["action"] = "delete";
  CHECK_THROWS_AS(build_person_request(in), IrError);
  auto none = company();
  none.email.clear();
  CHECK_THROWS_AS(build_person_request(none), IrError);
}

TEST_CASE("person: verify after the erasure", "[person]") {
  auto in = company();
  in.rules["sources"]["partners"]["fields"] = json::array({"name", "email"});
  in.rules["sources"]["notes"] = json::parse(R"({"action": "delete"})");
  const auto plan = build_person_request(in).plan;
  auto after = company();
  after.sources[0].data["records"] = json::parse(R"([{"id": "c3", "email": "bob@example.org"}, {"id": "c4", "email": "zed@example.org"}])");
  after.sources[1].data["records"][0]["name"] = false;  // Odoo's empty
  after.sources[1].data["records"][0]["email"] = nullptr;
  after.sources[3].data["records"] = json::array();
  auto check = verify_person_request(plan, after);
  CHECK(check["failed"] == 0);
  CHECK(check["undecided"] == 1);  // c3 still to decide
  CHECK_FALSE(check["ok"].get<bool>());
  // A duplicate left behind fails, and so would a new record holding the identity.
  after.sources[0].data["records"].push_back(json::parse(R"({"id": "c2", "email": "ann@example.org"})"));
  after.sources[3].data["records"].push_back(json::parse(R"({"id": "n9", "email": "ann@example.org"})"));
  check = verify_person_request(plan, after);
  CHECK(check["failed"] == 2);
  REQUIRE(check["still_holding_the_identity"].size() == 1);
  CHECK(check["still_holding_the_identity"][0]["id"] == "n9");
}

TEST_CASE("person: decisions on what was asked; overwritten fields checked", "[person]") {
  auto in = company();
  in.phone = "+447700900001";  // c3 holds it: decided not theirs below
  in.rules["sources"]["partners"] = json::parse(R"({"action": "anonymise", "fields": ["email"], "set": {"name": "Erased person"}})");
  in.decided["crm:c3"] = false;
  in.decided["notes:n1"] = true;  // not an "ask" for sharing a key: a missing rule stays "ask"
  const auto plan = build_person_request(in).plan;
  CHECK(!rec(plan, "crm", "c3"));
  REQUIRE(plan["decided_not_theirs"].size() == 1);
  CHECK((*rec(plan, "partners", 7))["set"]["name"] == "Erased person");
  CHECK(plan["warnings"].empty());
  auto after = company();
  after.sources[1].data["records"][0]["email"] = false;
  after.sources[1].data["records"][0]["name"] = "Ann";  // not overwritten
  const auto check = verify_person_request(plan, after);
  bool partner_failed = false;
  for (const auto& c : check["checks"])
    if (c["tool"] == "partners") partner_failed = c["result"] == "failed" && c["detail"].get<std::string>().find("name") != std::string::npos;
  CHECK(partner_failed);
  // The record decided not theirs still holds the shared phone: that's not a failure.
  for (const auto& h : check["still_holding_the_identity"]) CHECK(h["id"] != "c3");
}

TEST_CASE("person: a shared phone with another email is asked; dotted source names in declared ids", "[person]") {
  PersonInputs in;
  in.email = "ann@example.org";
  in.phone = "+44 7700 900001";
  in.link.keys = {parse_link_key("acc.invoices.partner_id=acc.partners")};
  in.sources = {
      {"crm.contacts", json::parse(R"({"tool": "crm.contacts", "records": [
          {"id": "c1", "email": "ann@example.org", "phone": "+447700900001"},
          {"id": "c9", "email": "fam@example.org", "phone": "+447700900001"},
          {"id": "c8", "phone": "+447700900001"}]})")},
      {"acc.partners", json::parse(R"({"tool": "acc.partners", "records": [{"id": 7, "email": "ann@example.org"}]})")},
      {"acc.invoices", json::parse(R"({"tool": "acc.invoices", "records": [{"id": 70, "partner_id": 7}]})")}};
  in.rules = json::parse(R"({"sources": {"crm.contacts": {"action": "delete"}, "acc.partners": {"action": "delete"},
                                         "acc.invoices": {"action": "keep"}}})");
  const auto plan = build_person_request(in).plan;
  CHECK((*rec(plan, "crm.contacts", "c1"))["action"] == "delete");
  CHECK((*rec(plan, "crm.contacts", "c9"))["action"] == "ask");     // the phone, but someone else's email
  CHECK((*rec(plan, "crm.contacts", "c8"))["action"] == "delete");  // the phone and nothing that contradicts it
  REQUIRE(rec(plan, "acc.invoices", 70));
  CHECK((*rec(plan, "acc.invoices", 70))["action"] == "keep");
}

TEST_CASE("person: an id that is personal data is a token in the plan, mapped only in the ids file", "[person]") {
  PersonInputs in;
  in.email = "ann@example.org";
  in.sources = {{"leads", json::parse(R"({"tool": "leads", "records": [{"id": "ann@example.org", "email": "ann@example.org"},
                                                                       {"id": "bob@example.org", "email": "bob@example.org"}]})")}};
  in.rules = json::parse(R"({"sources": {"leads": {"action": "delete"}}})");
  const auto res = build_person_request(in);
  CHECK(res.plan.dump().find("ann@") == std::string::npos);  // nothing in the plan names her
  const std::string tok = res.plan["records"][0]["id"].get<std::string>();
  CHECK(tok.rfind("personal-id-", 0) == 0);
  CHECK(res.ids["ids"][tok] == "ann@example.org");
  CHECK(res.exported["records"][0]["plan_id"] == tok);
  auto after = in;
  after.sources[0].data["records"] = json::parse(R"([{"id": "bob@example.org", "email": "bob@example.org"}])");
  CHECK(verify_person_request(res.plan, after, res.ids)["ok"] == true);
  CHECK_THROWS_AS(verify_person_request(res.plan, after), IrError);  // without the ids, it can't check
}

TEST_CASE("person: a shared mailbox is asked about, never erased; link links nothing through it", "[person]") {
  PersonInputs in;
  in.email = "info@acme.example";
  in.sources = {{"shop", json::parse(R"({"tool": "shop", "records": [{"id": 1, "email": "info@acme.example", "name": "Ann"}]})")},
                {"crm", json::parse(R"({"tool": "crm", "records": [{"id": "c1", "email": "info@acme.example", "name": "Bob"}]})")},
                {"helpdesk", json::parse(R"({"tool": "helpdesk", "records": [{"id": "h1", "email": "Info@Acme.example", "name": "Cy"}]})")}};
  in.rules = json::parse(R"({"sources": {"shop": {"action": "delete"}, "crm": {"action": "delete"}, "helpdesk": {"action": "delete"}}})");
  const auto plan = build_person_request(in).plan;
  REQUIRE(plan["records"].size() == 3);
  for (const auto& r : plan["records"]) CHECK(r["action"] == "ask");
  CHECK(shared_mailbox("sales+eu@acme.example"));
  CHECK_FALSE(shared_mailbox("ann@acme.example"));
  const auto linked = link_records(in.sources, in.link);
  CHECK(linked["clusters"].empty());  // three people sharing a mailbox are not one person
}

TEST_CASE("person: a duplicated id exports the person's own row, and is never verified by id alone", "[person]") {
  PersonInputs in;
  in.email = "ann@example.org";
  in.sources = {{"crm", json::parse(R"({"tool": "crm", "records": [
      {"id": "d1", "email": "bob@example.org", "name": "Bob"},
      {"id": "d1", "email": "ann@example.org", "name": "Ann"}]})")}};
  in.rules = json::parse(R"({"sources": {"crm": {"action": "delete"}}})");
  const auto res = build_person_request(in);
  // The export: Ann's own row, under the linker's name for it.
  REQUIRE(res.exported["records"].size() == 1);
  const auto& ex = res.exported["records"][0];
  CHECK(ex["id"] == "d1#2");
  REQUIRE(ex["record"].is_object());
  CHECK(ex["record"]["name"] == "Ann");
  // The plan marks it: the id is shared.
  const auto r = rec(res.plan, "crm", "d1#2");
  REQUIRE(r);
  CHECK((*r)["duplicate_id"] == true);
  // Ann's row deleted, Bob's left: by id alone, d1#2 looks gone; it mustn't be reported done.
  auto after = in;
  after.sources[0].data["records"] = json::parse(R"([{"id": "d1", "email": "bob@example.org", "name": "Bob"}])");
  auto check = verify_person_request(res.plan, after);
  REQUIRE(check["checks"].size() == 1);
  CHECK(check["checks"][0]["result"] == "failed");
  CHECK(check["checks"][0]["detail"].get<std::string>().find("by hand") != std::string::npos);
  CHECK_FALSE(check["ok"].get<bool>());
  // No row with that id left at all: the deletion is certain.
  after.sources[0].data["records"] = json::array();
  check = verify_person_request(res.plan, after);
  CHECK(check["checks"][0]["result"] == "ok");
  CHECK(check["ok"].get<bool>());
}
