#pragma once
// optum access-plan (docs/plans/access-and-permissions.md, item 2): the exact access Optum asks for,
// per phase, generated from the deployment file and the stage's generated services. A proposal for
// the company's security team to review, change and apply in their own tools: Optum creates no
// identity and grants nothing.
//   1 read       optum-reader: read on the code and the tool exports the deployment names
//   2 observe    optum-recorder: a place on the network path to each system in scope; only systems
//                whose terms allow observing them: forbidden, unclear or none recorded, left out and named
//   3 analyse    optum-analyst: no network at all
//   4 rehearse   optum-rehearse: a staging copy (pseudonymised) of the systems the stage touches
//   5 change     optum-operator: write on this stage's switch points only (what runs each service's
//                target), for the switch window, each action approved (two people where a step
//                writes a regulated record)
//   6 run        one account per service per kept system: exactly the operations its plan uses,
//                read or write
//   7 fix        optum-fixer: pull requests on the code's repositories, never a push
// Each line names its evidence (the deployment's entry, the plan's step).

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct AccessPlanInputs {
  nlohmann::json deployment;                      // required
  std::vector<std::filesystem::path> services;    // generated services (plan.json, answers.json): the stage
  std::string stage;                              // a name for the title
};

nlohmann::ordered_json access_plan(const AccessPlanInputs& in);
std::string access_plan_markdown(const nlohmann::ordered_json& plan);

}  // namespace optum
