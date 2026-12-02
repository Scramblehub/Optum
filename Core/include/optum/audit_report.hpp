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
};

nlohmann::ordered_json audit_report(const AuditReportInputs& in);
std::string audit_report_markdown(const nlohmann::ordered_json& report);

}  // namespace optum
