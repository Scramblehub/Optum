#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "optum/dashboard.hpp"

using namespace optum;
using Catch::Approx;
using nlohmann::json;

namespace {

json session(const std::string& vendor, const std::string& start, double seconds) {
  return {{"vendor", vendor}, {"start", start}, {"seconds", seconds}, {"browser", "Chrome"}, {"visits", 1}};
}

json tool(const std::string& vendor, const std::string& decision, bool added = false) {
  return {{"vendor", vendor}, {"category", "x"}, {"decision", decision}, {"added", added}};
}

const json* find(const json& tools, const std::string& vendor) {
  for (const auto& t : tools)
    if (t["vendor"] == vendor) return &t;
  return nullptr;
}

DashboardInputs base() {
  DashboardInputs in;
  in.as_of = "2026-12-05";
  in.weeks = 4;  // 2026-11-08 .. 2026-12-05
  in.detected = {{"window_days", 28},
                 {"sessions", json::array({session("HubSpot", "2026-11-08T09:00:00Z", 3600),     // week 0, its first day
                                           session("HubSpot", "2026-11-14T09:00:00Z", 1800),     // week 0, its last day
                                           session("HubSpot", "2026-12-05T09:00:00Z", 7200),     // week 3, the last day counted
                                           session("HubSpot", "2026-11-07T09:00:00Z", 99999),    // before the window
                                           session("HubSpot", "2026-12-06T09:00:00Z", 99999),    // after it
                                           session("Notion", "2026-11-20T09:00:00Z", 900),       // week 1
                                           session("Netflix", "2026-11-20T09:00:00Z", 9000),     // personal: never shown
                                           session("Salesforce", "2026-11-21T09:00:00Z", 600)})}};  // skipped
  in.tools = json::array({tool("HubSpot", "include"), tool("Notion", ""), tool("Netflix", "personal"), tool("Salesforce", "exclude"),
                          tool("Typeform", "include"), tool("QuickBooks", "include", true)});
  return in;
}

}  // namespace

TEST_CASE("dashboard: use is bucketed into whole weeks ending on as_of") {
  const json d = dashboard(base());
  CHECK(d["weeks"] == json::array({"2026-11-08", "2026-11-15", "2026-11-22", "2026-11-29"}));
  const json* h = find(d["tools"], "HubSpot");
  REQUIRE(h);
  CHECK((*h)["weekly_hours"] == json::array({1.5, 0.0, 0.0, 2.0}));
  CHECK((*h)["hours"].get<double>() == Approx(3.5));
  CHECK((*h)["active_days"] == 3);
  CHECK((*h)["last_used"] == "2026-12-05");
  // The total is over what's shown: HubSpot and the undecided Notion.
  CHECK(d["weekly_hours"] == json::array({1.5, 0.25, 0.0, 2.0}));
  CHECK(d["hours"].get<double>() == Approx(3.75));
  CHECK(d["active_days"] == 4);
}

TEST_CASE("dashboard: personal and skipped tools never appear; undecided ones do, and are counted") {
  const json d = dashboard(base());
  CHECK_FALSE(find(d["tools"], "Netflix"));
  CHECK_FALSE(find(d["tools"], "Salesforce"));
  REQUIRE(find(d["tools"], "Notion"));
  CHECK((*find(d["tools"], "Notion"))["decision"].is_null());
  CHECK(d["counts"] == json({{"found", 5}, {"included", 3}, {"skipped", 1}, {"personal", 1}, {"undecided", 1}}));
  const json* t = find(d["tools"], "Typeform");
  REQUIRE(t);
  CHECK((*t)["hours"].get<double>() == 0);
  CHECK((*t)["last_used"].is_null());
}

TEST_CASE("dashboard: without a report there are no prices, and it says so") {
  const json d = dashboard(base());
  CHECK(d["money"].is_null());
  bool undecided = false, no_prices = false;
  for (const auto& a : d["attention"]) {
    undecided |= a["kind"] == "undecided" && a["count"] == 1;
    no_prices |= a["kind"] == "no_prices";
  }
  CHECK(undecided);
  CHECK(no_prices);
  for (const auto& t : d["tools"]) CHECK(t["per_hour"].is_null());
}

TEST_CASE("dashboard: the last report's prices, verdicts and renewals join each tool") {
  DashboardInputs in = base();
  in.audit = {{"currency", "GBP"},
              {"summary", {{"monthly_spend", 103.0}, {"potential_monthly_saving", 29.0}}},
              {"if_you_build", {{"monthly_saving", 45.0}}},
              {"decisions", json::array({{{"tool", "HubSpot"}, {"monthly", 45.0}, {"decision", "build"}},
                                         {{"tool", "Typeform"}, {"monthly", 29.0}, {"decision", "cancel"}},
                                         {{"tool", "Notion"}, {"monthly", 10.0}, {"decision", "keep"}},
                                         {{"tool", "QuickBooks"}, {"monthly", 19.0}, {"decision", "keep"}}})},
              {"renewals", json::array({{{"tool", "Typeform"}, {"renews", "2026-12-12"}}, {{"tool", "HubSpot"}, {"renews", "2027-01-01"}}})}};
  const json d = dashboard(in);
  CHECK(d["money"] == json({{"currency", "GBP"}, {"monthly_spend", 103.0}, {"saving_monthly", 29.0}, {"build_saving_monthly", 45.0}}));

  const json* h = find(d["tools"], "HubSpot");
  CHECK((*h)["monthly"] == 45.0);
  CHECK((*h)["action"] == "build");
  CHECK((*h)["renews"] == "2027-01-01");
  // 28 days of a £45 month over 3.5 hours.
  CHECK((*h)["per_hour"].get<double>() == Approx(45.0 * 28 / 30.4375 / 3.5).margin(0.01));
  // Under an hour of use: no per-hour figure, it would mean nothing.
  CHECK((*find(d["tools"], "Notion"))["per_hour"].is_null());

  // The biggest bill first.
  CHECK(d["tools"][0]["vendor"] == "HubSpot");
  CHECK(d["tools"][1]["vendor"] == "Typeform");

  // Typeform: to cancel, renewing within two weeks. Notion: paid, under an hour of use. QuickBooks was added
  // by hand (its use isn't seen), so it isn't called unused. No "no prices" once there's a report.
  const json& a = d["attention"];
  REQUIRE(a.size() >= 2);
  CHECK(a[0] == json({{"kind", "cancel_before"}, {"vendor", "Typeform"}, {"monthly", 29.0}, {"date", "2026-12-12"}}));
  CHECK(a[1]["kind"] == "paid_unused");
  CHECK(a[1]["vendor"] == "Notion");
  for (const auto& x : a) {
    CHECK(x["kind"] != "no_prices");
    CHECK(x.value("vendor", "") != "QuickBooks");
  }
}

TEST_CASE("dashboard: a cancellation further off is still listed, without the deadline") {
  DashboardInputs in = base();
  in.audit = {{"decisions", json::array({{{"tool", "Typeform"}, {"monthly", 29.0}, {"decision", "cancel"}}})},
              {"renewals", json::array({{{"tool", "Typeform"}, {"renews", "2027-02-01"}}})},
              {"summary", {{"monthly_spend", 29.0}}}};
  const json d = dashboard(in);
  CHECK(d["attention"][0]["kind"] == "cancel");
  CHECK(d["attention"][0]["date"] == "2027-02-01");
}
