#pragma once
// optum ledger: the savings ledger (docs/plans/end-goal-gaps.md, gap 3). From real invoices, never
// typed figures: each month, what was paid before against what is paid now, per tool retired, Optum's
// own costs taken off honestly (hosting, maintenance, the care plan, a risk margin), every figure with
// its basis (the invoices it comes from). And the subscription's price, from the software's
// complexity and the company's size, capped below the old bill.
//
// Invoices: an accounting export, CSV (a header row) or JSON lines, one invoice each. Columns, by any
// of their usual names: vendor (supplier, payee), invoice (number, id), date (issued), period_start
// and period_end (service period; else the invoice's month), amount (total, net), currency.
// An invoice's amount is spread over its service period's days, month by month.
//
// Tools: the deployment's systems; a system's "vendor" (else its name) matches invoices' vendor,
// case-insensitively; "retired": "YYYY-MM-DD" marks it gone.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace optum {

struct LedgerInputs {
  std::vector<std::filesystem::path> invoices;  // files (CSV or JSON lines)
  nlohmann::json deployment;                     // the deployment file (systems: vendor, retired)
  nlohmann::json optum_costs;                    // Optum's own monthly costs, each with its basis (optional)
  nlohmann::json pricing;                        // the pricing rule and the measures it prices (optional)
  std::string from, to;                          // months shown, YYYY-MM (default: all invoiced months)
  int baseline_months = 6;                       // months before retirement the baseline averages
};

// Throws IrError on unreadable invoices or a currency mismatch.
nlohmann::ordered_json build_ledger(const LedgerInputs& in);
std::string ledger_markdown(const nlohmann::ordered_json& ledger);

}  // namespace optum
