#pragma once
// optum proposal: a stage's proposed layout, set against today's (docs/plans/workbench.md §1). The
// suite draws it: the systems in the Scene, the flows in Flows, the back-end services and their
// steps. Optum proposes the layout of systems, flows and back end only; the frontend is the
// developers' (docs/plans/workbench.md).
//
// Assembled from what Optum already produces, never invented:
//   - today: the model of the period before the stage (systems, components, the simplicity
//     figures), and each plan's steps, which are what the old component does now;
//   - proposed: the services the plans describe (and any built by hand, named with the components
//     they replace), the systems the stage retires taken out, and every plan step that lands on a
//     retired system moved into the service's own store;
//   - numbers: each with its basis. "measured" when an after-model exists (compare_models),
//     "projected" from the plans and the retirements when it doesn't; "replayed" for the replay
//     verdicts; the cost case's own firmness; "measured (holdings)" for the places a person is kept
//     from optum link reports.
// Checks it makes: a retired system still used by a component the stage doesn't replace; a plan
// whose target isn't in the model; a plan question still open.
//
// Data (the "data" section): every record a plan step creates, classed by where its fields come
// from in the plan: a pure copy of the case record (copies and constants only), derived from it
// (templates or lookups too), or holding data of its own (a value the plan can't explain). A pure
// copy kept in the service's own store is proposed as a reference instead; a copy a kept system
// needs stays, linked by identity, the kept system owning its fields; a regulated record (declared
// in the deployment) is never merged or rewritten. With optum link reports, the pairs of systems
// that hold the same people, before and after.

#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace optum {

struct HandBuilt {
  std::string name;                     // the service, as people call it
  std::vector<std::string> replaces;    // the components it replaces (model ids)
};

struct ProposalInputs {
  std::string stage;                                  // e.g. "stage 2: the spreadsheet and the forms tool"
  nlohmann::ordered_json before;                      // optum model -f json, the period before the stage
  std::optional<nlohmann::ordered_json> after;        // the period after, once the stage has run
  std::vector<nlohmann::ordered_json> plans;          // optum plan-service -f json, one per service
  std::vector<nlohmann::ordered_json> replays;        // optum replay run -f json
  std::optional<nlohmann::ordered_json> cost;         // optum cost -f json
  std::optional<nlohmann::ordered_json> link_before;  // optum link over the systems' people, before
  std::optional<nlohmann::ordered_json> link_after;   // and after
  std::vector<std::string> retire;                    // systems the stage retires
  std::vector<HandBuilt> hand_built;                  // services built by hand, not from a plan
  std::optional<nlohmann::json> deployment;           // what runs where: its regulated records are never merged
};

// Throws IrError on inputs that aren't what they claim to be (a model without systems, a plan
// without steps).
nlohmann::ordered_json build_proposal(const ProposalInputs& in);
std::string proposal_markdown(const nlohmann::ordered_json& proposal);

// Changes beyond like-for-like, each with its evidence, from the plans (poll or schedule -> event,
// search then create, a read nothing uses) and the model (the same work done more than once).
// build_proposal lists them; optum next uses them for the next round after a stage.
nlohmann::ordered_json find_optimizations(const std::vector<nlohmann::ordered_json>& plans, const nlohmann::ordered_json& model);
}  // namespace optum
