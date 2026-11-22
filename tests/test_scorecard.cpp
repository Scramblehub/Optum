#include <catch2/catch_test_macros.hpp>

#include "optum/ir.hpp"
#include "optum/scorecard.hpp"

using namespace optum;
using ojson = nlohmann::ordered_json;

namespace {

ojson model(int paid, int lines) {
  return ojson::parse(R"({"simplicity": {"figures": [
      {"name": "services paid for", "value": )" + std::to_string(paid) + R"(, "unit": "systems", "evidence": ["declared"]},
      {"name": "lines of glue", "value": )" + std::to_string(lines) + R"(, "unit": "lines", "evidence": ["static"]}]},
    "usage": {"services": [{"system": "crm", "kinds_of_record": {"share": 7.1}},
                           {"system": "shop", "kinds_of_record": {"share": 25.0}}],
              "without_a_description": ["sheets"]},
    "components": [{"replaceability": {"class": "essential"}}, {"replaceability": {"class": "unknown"}}],
    "capabilities": [{"name": "billing", "implementations": [{"covers": ["creates invoice"]}, {"covers": ["creates invoice"]}]}],
    "workflows": {"case": "shop orders", "cases": 40, "writes_not_linked": 3}})");
}

const ojson* metric(const ojson& card, const std::string& name) {
  for (const auto& m : card["metrics"])
    if (m["name"] == name) return &m;
  return nullptr;
}

}  // namespace

TEST_CASE("scorecard: every number copied from its report, with its basis and source", "[scorecard]") {
  ScorecardInputs in;
  in.label = "now";
  in.model = model(7, 100);
  in.cost = ojson::parse(R"({"currency": "GBP", "monthly": {"owning": 30.0, "saas": 60.0, "saving": 30.0},
                             "break_even_months": 4.0, "firmness": "illustrative: made-up bills"})");
  in.replays = {ojson::parse(R"({"target": "py:leads", "summary": {"cases": 40, "equivalent": 38, "coverage": 95.0}})")};
  in.scores = {{"python", ojson::parse(R"({"edges": {"precision": 1.0, "recall": 0.95}})")}};
  const auto card = build_scorecard(in);
  REQUIRE(metric(card, "services paid for"));
  CHECK((*metric(card, "services paid for"))["value"] == 7);
  CHECK((*metric(card, "services paid for"))["basis"] == "measured (declared)");
  CHECK((*metric(card, "services using under 20% of what they offer"))["value"] == 1);
  CHECK((*metric(card, "paid services without a published description"))["value"] == 1);
  CHECK((*metric(card, "capabilities done more than once"))["value"] == 1);
  CHECK((*metric(card, "owning, a month"))["basis"] == "illustrative");
  CHECK((*metric(card, "py:leads: cases agreeing"))["value"] == 95.0);
  CHECK((*metric(card, "python: edge recall"))["better"] == "higher");
  CHECK(card["groups"].size() >= 6);
  CHECK((*metric(card, "lines of glue"))["previous"].is_null());  // no history: first
}

TEST_CASE("scorecard: the trend since the last scorecard, by which way is better", "[scorecard]") {
  ScorecardInputs before;
  before.label = "before";
  before.model = model(7, 100);
  ScorecardInputs after;
  after.label = "after";
  after.model = model(5, 120);
  after.history = {build_scorecard(before)};
  const auto card = build_scorecard(after);
  const auto& paid = *metric(card, "services paid for");
  CHECK(paid["previous"] == 7);
  CHECK(paid["change"] == -2.0);
  CHECK(paid["trend"] == "better");
  CHECK((*metric(card, "lines of glue"))["trend"] == "worse");
  CHECK((*metric(card, "crm: kinds of record used"))["trend"] == "same");
  CHECK(scorecard_markdown(card).find("7 → 5 (better)") != std::string::npos);
}

TEST_CASE("scorecard: nothing to score is refused", "[scorecard]") {
  CHECK_THROWS_AS(build_scorecard(ScorecardInputs{}), IrError);
}
