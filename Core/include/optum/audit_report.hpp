#pragma once
// optum audit-report: Optum Audit as one document (docs/plans/end-goal-gaps.md, gap 4). It brings
// together what discovery found (every tool, its cost, renewal, users and unused seats), what the
// model measured (which paid services are used, capabilities done more than once, glue that could
// go), and the savings ledger's baselines when there is one; and proposes stages, cheapest to act on
// first, each with the saving it would bring and that saving's basis. Every number names where it
// came from; nothing is estimated that the inputs don't hold.

#include <nlohmann/json.hpp>
#include <string>

namespace optum {

struct AuditReportInputs {
  nlohmann::json discovery;  // optum discover -f json (required)
  nlohmann::json model;      // optum model -f json (optional: usage, overlap, glue)
  nlohmann::json ledger;     // optum ledger -f json (optional: baselines from invoices)
  std::string company;       // a name for the title
  int renewals_days = 90;    // renewals shown in the calendar: within this many days
  // The activity logs attached beside the brief (activity_log.hpp), for it to point to: {"apps": {"file",
  // "rows"}, "calls": {"file", "rows"}}. Not printed in any report.
  nlohmann::json logs;
};

nlohmann::ordered_json audit_report(const AuditReportInputs& in);
std::string audit_report_markdown(const nlohmann::ordered_json& report);
// The same report as a brief for the person's own AI ("Build your own software, save money"): the role,
// the ground rules, every tool with its decision and evidence, what to build (records, what it must do,
// acceptance checks), how to connect what's kept, the workflows seen, the application's shape (one app,
// a layered hierarchy), milestones to cutover, the savings and their basis, the questions to ask the
// person, and the whole decision set as JSON. Verbose on purpose: a model builds from it unaided.
std::string audit_handoff_markdown(const nlohmann::ordered_json& report);

}  // namespace optum
