#include <catch2/catch_test_macros.hpp>

#include "optum/ir.hpp"
#include "optum/link.hpp"

using namespace optum;
using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

namespace {

LinkSource src(const std::string& tool, json records) { return {tool + ".json", {{"tool", tool}, {"records", std::move(records)}}}; }

ojson run(const std::vector<LinkSource>& sources, LinkOptions opt = {}) { return link_records(sources, opt); }

// The cluster holding (tool, id), or null.
ojson cluster_of(const ojson& r, const std::string& tool, const json& id) {
  for (const auto& c : r["clusters"])
    for (const auto& x : c["records"])
      if (x["tool"] == tool && x["id"] == id) return c;
  return nullptr;
}

bool together(const ojson& r, const std::string& t1, const json& id1, const std::string& t2, const json& id2) {
  const ojson c = cluster_of(r, t1, id1);
  return !c.is_null() && c == cluster_of(r, t2, id2);
}

}  // namespace

TEST_CASE("link: emails are trimmed and lower-cased, nothing more") {
  const auto r = run({src("crm", {{{"id", "c1"}, {"email", "  John.Smith@Example.COM "}},
                                  {{"id", "c2"}, {"email", "anna+shop@example.com"}},
                                  {{"id", "c3"}, {"email", "mary.lee@example.com"}}}),
                      src("shop", {{{"id", 1}, {"email", "john.smith@example.com"}},
                                   {{"id", 2}, {"email", "anna@example.com"}},
                                   {{"id", 3}, {"email", "marylee@example.com"}}})});
  REQUIRE(together(r, "crm", "c1", "shop", 1));
  const auto link = cluster_of(r, "crm", "c1")["links"][0];
  CHECK(link["key"] == "email");
  CHECK(link["value"] == "john.smith@example.com");
  CHECK(link["a"]["field"] == "email");
  // A +tag or a dropped dot is a different address for many providers: no link.
  CHECK(cluster_of(r, "crm", "c2").is_null());
  CHECK(cluster_of(r, "crm", "c3").is_null());
  CHECK(r["counts"]["clusters"] == 1);
}

TEST_CASE("link: the same name, address and everything else never links") {
  const json same = {{"first_name", "John"}, {"last_name", "Smith"}, {"name", "John Smith"}, {"street", "1 High Street"},
                     {"city", "Oxford"}, {"zip", "OX1 1AA"}, {"total_cents", 4400}};
  json a = same, b = same;
  a["id"] = 7;
  a["email"] = "john.smith1@example.com";
  b["id"] = 8;
  b["email"] = "john.smith2@example.com";
  json c = same;
  c["id"] = "crm-1";  // no key at all: never linked by its name
  const auto r = run({src("accounting", {a}), src("shop", {b}), src("crm", {c})});
  CHECK(r["counts"]["clusters"] == 0);
  CHECK(r["counts"]["unlinked_records"] == 3);
  CHECK(r["unlinked"][2]["why"] == "no identity key");
}

TEST_CASE("link: a nested email is the record's own; one naming another party isn't") {
  const auto r = run({src("shop", {{{"id", 101}, {"billing", {{"email", "Ann@Example.com"}, {"phone", "+44 7700 900123"}}}},
                                   {{"id", 5000}, {"type", "order"}, {"customer", {{"email", "ann@example.com"}}}}}),
                      src("crm", {{{"id", "c1"}, {"email", "ann@example.com"}}}),
                      src("payments", {{{"id", "ch_1"}, {"receipt_email", "ann@example.com"}, {"notes", "ann@example.com"}}})});
  REQUIRE(together(r, "shop", 101, "crm", "c1"));
  const auto c = cluster_of(r, "shop", 101);
  CHECK(c["records"].size() == 2);
  CHECK(c["links"][0]["a"]["field"] == "billing.email");
  CHECK(cluster_of(r, "shop", 5000).is_null());     // the order's customer.email: a reference
  CHECK(cluster_of(r, "payments", "ch_1").is_null());  // receipt_email, notes: references
  bool reference_seen = false;
  for (const auto& f : r["by_tool"]["payments"]["fields"])
    if (f["field"] == "receipt_email") reference_seen = f["use"].get<std::string>().rfind("reference", 0) == 0;
  CHECK(reference_seen);
}

TEST_CASE("link: a declared external id links to the other tool's record by its id") {
  LinkOptions opt;
  opt.keys.push_back(parse_link_key("crm.meta.shop_customer=shop"));
  const auto r = run({src("crm", {{{"id", "c1"}, {"meta", {{"shop_customer", "101"}}}},  // text "101" = shop's 101
                                  {{"id", "c2"}, {"meta", {{"shop_customer", 999}}}}}),
                      src("shop", {{{"id", 101}, {"first_name", "Ann"}}, {{"id", 102}}})},
                     opt);
  REQUIRE(together(r, "crm", "c1", "shop", 101));
  const auto link = cluster_of(r, "crm", "c1")["links"][0];
  CHECK(link["key"] == "id");
  CHECK(link["value"] == "shop:101");
  CHECK(cluster_of(r, "crm", "c2").is_null());
  CHECK_THROWS_AS(parse_link_key("crm.field"), IrError);
  CHECK_THROWS_AS(parse_link_key("crm=shop"), IrError);
}

TEST_CASE("link: links are transitive") {
  const auto r = run({src("shop", {{{"id", 1}, {"email", "a@example.com"}, {"phone", "+44 7700 900001"}}}),
                      src("crm", {{{"id", "c1"}, {"email", "a@example.com"}}}),
                      src("helpdesk", {{{"id", 9}, {"email", "a.other@example.com"}, {"phone", "+447700900001"}}})});
  REQUIRE(r["counts"]["clusters"] == 1);
  CHECK(together(r, "crm", "c1", "helpdesk", 9));  // through the shop: email, then phone
  CHECK(r["clusters"][0]["links"].size() == 2);
}

TEST_CASE("link: a key on two records of one tool links nothing") {
  // A household phone: two CRM contacts, one help desk record. Which of the two is it?
  const auto r = run({src("crm", {{{"id", "c1"}, {"phone", "+44 7700 900002"}}, {{"id", "c2"}, {"phone", "+44 (7700) 900-002"}}}),
                      src("helpdesk", {{{"id", 1}, {"phone", "+447700900002"}}})});
  CHECK(r["counts"]["clusters"] == 0);
  REQUIRE(r["conflicts"].size() == 1);
  CHECK(r["conflicts"][0]["type"] == "key on several records of one tool");
  CHECK(r["conflicts"][0]["tool"] == "crm");
  CHECK(r["conflicts"][0]["records"].size() == 2);
}

TEST_CASE("link: a cluster that would join two records of one tool is held, not merged") {
  // crm c1 -email- shop 1 -phone- crm c2: two CRM contacts joined only through the shop.
  const auto r = run({src("crm", {{{"id", "c1"}, {"email", "x@example.com"}}, {{"id", "c2"}, {"phone", "+44 7700 900003"}}}),
                      src("shop", {{{"id", 1}, {"email", "x@example.com"}, {"phone", "+44 7700 900003"}}}),
                      src("forms", {{{"id", "f1"}, {"email", "y@example.com"}}, {{"id", "f2"}, {"email", "Y@example.com "}}})});
  CHECK(r["counts"]["clusters"] == 0);
  CHECK(r["counts"]["held_in_conflicts"] == 3);
  bool joined = false;
  for (const auto& k : r["conflicts"])
    if (k["type"] == "joins records of one tool") {
      joined = true;
      CHECK(k["same_tool"][0]["tool"] == "crm");
      CHECK(k["records"].size() == 3);
      CHECK(k["links"].size() == 2);
    }
  CHECK(joined);
  // Two form responses with one address: also reported, not merged.
  CHECK(r["conflicts"].size() == 2);
}

TEST_CASE("link: phones need a country code, or --phone-country") {
  const std::vector<LinkSource> s = {src("crm", {{{"id", "c1"}, {"phone", "07700 900004"}}}),
                                     src("shop", {{{"id", 1}, {"billing", {{"phone", "+44 7700 900004"}}}}}),
                                     src("helpdesk", {{{"id", 2}, {"phone", "0044 7700 900004"}}})};
  auto r = run(s);
  CHECK(together(r, "shop", 1, "helpdesk", 2));
  CHECK(cluster_of(r, "crm", "c1").is_null());
  LinkOptions uk;
  uk.phone_country = "44";
  r = run(s, uk);
  CHECK(together(r, "crm", "c1", "shop", 1));
  CHECK(cluster_of(r, "crm", "c1")["links"][0]["value"] == "+447700900004");
}

TEST_CASE("link: --redact hides key values with a keyed hash") {
  LinkOptions opt;
  opt.redact = true;
  opt.redact_key = "k";
  const std::vector<LinkSource> s = {src("crm", {{{"id", "c1"}, {"email", "ann@example.com"}}}),
                                     src("shop", {{{"id", 1}, {"email", "ann@example.com"}}})};
  const auto r = run(s, opt);
  const std::string v = r["clusters"][0]["links"][0]["value"].get<std::string>();
  CHECK(v.rfind("h:", 0) == 0);
  CHECK(r.dump().find("ann@example.com") == std::string::npos);
  CHECK(run(s, opt)["clusters"][0]["links"][0]["value"] == v);  // the same key, the same hash
  opt.redact_key = "other";
  CHECK(run(s, opt)["clusters"][0]["links"][0]["value"] != v);
}

TEST_CASE("link: scored pairwise against a ground truth, ids compared as text") {
  LinkOptions opt;
  opt.truth = json{{"people",
                    {{"P1", {{{"tool", "crm"}, {"id", "c1"}}, {{"tool", "shop"}, {"id", "1"}}, {{"tool", "absent"}, {"id", 5}}}},
                     {"P2", {{{"tool", "crm"}, {"id", "c2"}}, {{"tool", "shop"}, {"id", 2}}}},
                     {"P3", {{{"tool", "crm"}, {"id", "c3"}}}}}}};
  // c3 shares a (wrong) email with shop 2: a false link. c2 and shop 2 share nothing: a miss.
  const auto r = run({src("crm", {{{"id", "c1"}, {"email", "a@example.com"}},
                                  {{"id", "c2"}, {"email", "b@example.com"}},
                                  {{"id", "c3"}, {"email", "c@example.com"}}}),
                      src("shop", {{{"id", 1}, {"email", "a@example.com"}}, {{"id", 2}, {"email", "c@example.com"}}})},
                     opt);
  const auto& s = r["score"];
  CHECK(s["truth_pairs"] == 2);
  CHECK(s["linked_pairs"] == 2);
  CHECK(s["correct_pairs"] == 1);
  CHECK(s["precision"] == 0.5);
  CHECK(s["recall"] == 0.5);
  REQUIRE(s["false_links"].size() == 1);
  CHECK(s["false_links"][0]["a"]["person"] == "P3");
  REQUIRE(s["miss_sample"].size() == 1);
  CHECK(s["miss_sample"][0]["why"] == "no shared identity key");
  CHECK(!link_markdown(r).empty());
}

TEST_CASE("link: places a person is kept, as far as identity shows") {
  const auto r = run({src("shop", {{{"id", 1}, {"email", "a@example.com"}}, {{"id", 2}, {"email", "b@example.com"}}}),
                      src("crm", {{{"id", "c1"}, {"email", "A@example.com"}}, {{"id", "c9"}, {"first_name", "No key"}}}),
                      src("sheets", {{{"id", "r1"}, {"email", "a@example.com"}}})});
  const auto& p = r["places"];
  CHECK(p["people"] == 3);  // a (3 tools), b (shop only), the record with no key (one tool: a lower bound)
  CHECK(p["by_systems"]["3"] == 1);
  CHECK(p["by_systems"]["1"] == 2);
  CHECK(p["max"] == 3);
  CHECK(p["in_more_than_one"] == 1);
}

TEST_CASE("link: a declared id on a source whose name has dots") {
  LinkOptions opt;
  opt.keys = {parse_link_key("acc.invoices.partner_id=acc.partners")};
  const auto r = run({src("acc.partners", json::parse(R"([{"id": 7, "email": "a@example.org"}])")),
                      src("acc.invoices", json::parse(R"([{"id": 70, "partner_id": 7}])"))},
                     opt);
  CHECK(together(r, "acc.partners", 7, "acc.invoices", 70));
}

TEST_CASE("link: a phone with its trunk digit in brackets after the country code") {
  LinkOptions opt;
  const auto r = run({src("crm", json::parse(R"([{"id": "c1", "phone": "+44 (0)7700 900123"}])")),
                      src("shop", json::parse(R"([{"id": 9, "phone": "+447700900123"}])"))},
                     opt);
  CHECK(together(r, "crm", "c1", "shop", 9));
}
