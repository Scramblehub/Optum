#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "optum/plans.hpp"

using namespace optum;
using Catch::Approx;
using nlohmann::json;

namespace {

json decision(const std::string& tool, const std::string& d, json monthly, const std::string& renews = "") {
  json x = {{"tool", tool}, {"decision", d}, {"monthly", monthly}, {"why", "because " + tool}};
  if (!renews.empty()) x["cost"] = {{"next_renewal", renews}};
  return x;
}

PlansInputs base() {
  PlansInputs in;
  json merge = decision("Calendly", "consolidate", 12);
  merge["into"] = "HubSpot";
  json seats = decision("Slack", "keep", 30);
  seats["also"] = "drop the seats nobody uses";
  in.audit = {{"currency", "GBP"},
              {"decisions", json::array({decision("Typeform", "cancel", 25, "2027-01-14"), decision("ChatGPT", "cancel", 10, "2026-12-20"),
                                         decision("Loom", "cancel", 8), merge, decision("HubSpot", "build", 45), decision("Notion", "build", 22),
                                         seats, decision("Stripe", "keep", json()), decision("Odd Tool", "decide", json())})}};
  in.dashboard = {{"tools", json::array({{{"vendor", "Typeform"}, {"hours", 0}, {"active_days", 0}, {"last_used", nullptr}, {"renews", "2027-01-14"}},
                                         {{"vendor", "HubSpot"}, {"hours", 12.5}, {"active_days", 30}, {"last_used", "2026-12-05"}}})}};
  in.done = json::object();
  return in;
}

const json* plan(const json& out, const std::string& id) {
  for (const auto& p : out["plans"])
    if (p["id"] == id) return &p;
  return nullptr;
}

}  // namespace

TEST_CASE("plans: findings grouped in order, with the evidence the Dashboard has") {
  const json out = plans(base());
  json groups = json::array();
  for (const auto& g : out["findings"]) groups.push_back(g["group"]);
  CHECK(groups == json::array({"unused", "same_job", "build", "keep", "decide"}));
  CHECK(out["findings"][0]["monthly"].get<double>() == Approx(43));
  CHECK(out["findings"][3]["monthly"].get<double>() == Approx(30));  // Stripe has no price: not counted, not zero
  const json& tf = out["findings"][0]["items"][0];
  CHECK(tf["vendor"] == "Typeform");
  CHECK(tf["why"] == "because Typeform");
  CHECK(tf["hours"] == 0);
  CHECK(tf["renews"] == "2027-01-14");
  CHECK(out["findings"][1]["items"][0]["into"] == "HubSpot");
  CHECK(out["findings"][2]["items"][0]["hours"].get<double>() == Approx(12.5));
  CHECK(out["currency"] == "GBP");
}

TEST_CASE("plans: cancelling first, soonest renewal first; then merges, seats, and one build plan") {
  const json out = plans(base());
  json ids = json::array();
  for (const auto& p : out["plans"]) ids.push_back(p["id"]);
  CHECK(ids == json::array({"cancel:ChatGPT", "cancel:Typeform", "cancel:Loom", "consolidate:Calendly", "seats:Slack", "build"}));
  const json* m = plan(out, "consolidate:Calendly");
  REQUIRE(m);
  CHECK((*m)["steps"].size() == 2);
  CHECK((*m)["steps"][0]["step"] == "move");
  CHECK((*m)["steps"][0]["into"] == "HubSpot");
  CHECK((*m)["steps"][0]["saves"].is_null());
  CHECK((*m)["steps"][1]["saves"] == 12);
  const json* b = plan(out, "build");
  REQUIRE(b);
  CHECK((*b)["tools"] == json::array({"HubSpot", "Notion"}));
  CHECK((*b)["monthly"].get<double>() == Approx(67));
  json steps = json::array();
  for (const auto& s : (*b)["steps"]) steps.push_back(s["id"]);
  CHECK(steps == json::array({"build:brief", "build:trial", "cancel:HubSpot", "cancel:Notion"}));
  CHECK(out["possible_monthly"].get<double>() == Approx(25 + 10 + 8 + 12 + 45 + 22));
  CHECK(out["saved_monthly"] == 0);
}

TEST_CASE("plans: what's ticked off is counted as saved; a plan is done when all its steps are") {
  PlansInputs in = base();
  in.done = {{"cancel:ChatGPT", "2026-12-06"}, {"move:Calendly", "2026-12-06"}, {"build:brief", "2026-12-06"}, {"cancel:Gone", "2026-11-01"}};
  json out = plans(in);
  CHECK(out["saved_monthly"].get<double>() == Approx(10));  // a move saves nothing yet; a tool no longer in the report counts nothing
  CHECK((*plan(out, "cancel:ChatGPT"))["done"] == true);
  CHECK((*plan(out, "cancel:ChatGPT"))["steps"][0]["done"] == "2026-12-06");
  CHECK((*plan(out, "consolidate:Calendly"))["done"] == false);
  in.done["cancel:Calendly"] = "2026-12-07";
  out = plans(in);
  CHECK((*plan(out, "consolidate:Calendly"))["done"] == true);
  CHECK(out["saved_monthly"].get<double>() == Approx(22));
}

TEST_CASE("plans: no report yet, nothing to plan") {
  PlansInputs in;
  in.audit = nullptr;
  const json out = plans(in);
  CHECK(out["findings"].empty());
  CHECK(out["plans"].empty());
  CHECK(out["saved_monthly"] == 0);
}
