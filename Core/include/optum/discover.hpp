#pragma once
// optum discover: the SaaS a company pays for and uses, including what nobody declared
// (docs/plans/end-goal-gaps.md, gap 2), from what it already has: sign-in logs (Okta, Entra, Google:
// who uses which app, when), expense and card exports (what is paid, how often), the egress host list
// (what its software talks to) and seat counts (admin APIs, contracts). Each found tool: where it was
// seen, whether the deployment declares it, its monthly cost and billing cadence, its next renewal
// (estimated from the charges), its users and active users (counted, by team: never named), its
// unused seats and what they cost. Merchants and apps that match no vendor are listed to check.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct DiscoverInputs {
  nlohmann::json catalog;                          // Core/catalog/vendors.json: vendor, category, domains
  std::vector<std::filesystem::path> sign_ins;     // app, user, time (and team), CSV or JSON lines
  std::vector<std::filesystem::path> expenses;     // merchant, amount, currency, date
  std::vector<std::filesystem::path> hosts;        // one host per line, or the observer's destinations.json
  nlohmann::json seats;                            // {"Slack": {"paid": 40, "basis": "admin API"}}
  nlohmann::json people;                           // {"<user>": "<team>"} (an HR export), optional
  nlohmann::json deployment;                       // what is declared (systems' vendor or name)
  nlohmann::json detected;                         // optum detect -f json (the tools the person chose): their use, from this computer;
                                                   // an entry {"vendor", "added": true}: a tool the person says they use
  std::vector<std::string> leave_out;              // vendors the person left out (skipped, personal): not reported, whatever the inputs say
  std::string as_of;                               // YYYY-MM-DD: "now" for activity and renewals (default: the latest date seen)
  int active_days = 30;                            // a user is active if seen in this many days before as_of
  std::string currency;                            // the expenses' currency when none of them says (the person's own); "" leaves it unknown
};

nlohmann::ordered_json discover(const DiscoverInputs& in);
std::string discover_markdown(const nlohmann::ordered_json& report);

}  // namespace optum
