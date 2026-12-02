// optum ledger: the savings ledger, from real invoices (ledger.hpp).
#include "optum/ledger.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "optum/ir.hpp"

namespace optum {
namespace {

using nlohmann::json;
using ojson = nlohmann::ordered_json;

struct Day {
  int y = 0, m = 0, d = 0;
};

std::optional<Day> parse_day(const std::string& s) {
  Day x;
  if (std::sscanf(s.c_str(), "%4d-%2d-%2d", &x.y, &x.m, &x.d) != 3 || x.m < 1 || x.m > 12 || x.d < 1 || x.d > 31) return std::nullopt;
  return x;
}

int days_in(int y, int m) {
  static const int d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0) ? 29 : d[m - 1];
}

long serial(const Day& x) {  // days since a fixed origin, for counting the days of a period
  long n = 0;
  for (int y = 2000; y < x.y; ++y) n += (y % 4 == 0 && y % 100 != 0) || y % 400 == 0 ? 366 : 365;
  for (int m = 1; m < x.m; ++m) n += days_in(x.y, m);
  return n + x.d;
}

std::string month_of(const Day& x) {
  char b[8];
  std::snprintf(b, sizeof b, "%04d-%02d", x.y, x.m);
  return b;
}

std::string next_month(const std::string& m) {
  int y = std::stoi(m.substr(0, 4)), mo = std::stoi(m.substr(5, 2)) + 1;
  if (mo > 12) mo = 1, ++y;
  char b[8];
  std::snprintf(b, sizeof b, "%04d-%02d", y, mo);
  return b;
}

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

double money(double v) { return std::round(v * 100.0) / 100.0; }

struct Invoice {
  std::string vendor, id, currency, file;
  Day start, end;
  double amount = 0;
};

std::vector<std::string> csv_row(const std::string& line) {
  std::vector<std::string> out;
  std::string cur;
  bool q = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (q) {
      if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') cur += '"', ++i;
      else if (c == '"') q = false;
      else cur += c;
    } else if (c == '"') {
      q = true;
    } else if (c == ',') {
      out.push_back(cur), cur.clear();
    } else if (c != '\r') {
      cur += c;
    }
  }
  out.push_back(cur);
  return out;
}

// A column's name as compared: lower case, spaces and dashes as underscores ("Invoice Number" is
// invoice_number).
std::string column(std::string k) {
  k = lower(k);
  for (auto& c : k)
    if (c == ' ' || c == '-') c = '_';
  return k;
}

// A field by any of its usual names.
std::string field(const json& r, std::initializer_list<const char*> names) {
  for (const char* n : names)
    for (const auto& [k, v] : r.items())
      if (column(k) == n) return v.is_string() ? v.get<std::string>() : v.is_null() ? "" : v.dump();
  return "";
}

std::vector<Invoice> read_invoices(const std::vector<std::filesystem::path>& files, std::vector<std::string>& skipped) {
  std::vector<json> rows;
  std::vector<std::string> from;
  for (const auto& f : files) {
    std::ifstream in(f);
    if (!in) throw IrError(f.string() + ": cannot open");
    std::string line;
    std::vector<std::string> header;
    bool csv = f.extension() == ".csv";
    while (std::getline(in, line)) {
      if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
      if (csv) {
        auto cells = csv_row(line);
        if (header.empty()) {
          header = cells;
          continue;
        }
        json r = json::object();
        for (std::size_t i = 0; i < header.size() && i < cells.size(); ++i) r[header[i]] = cells[i];
        rows.push_back(r), from.push_back(f.filename().string());
      } else {
        json r = json::parse(line, nullptr, false);
        if (r.is_object()) rows.push_back(r), from.push_back(f.filename().string());
        else skipped.push_back(f.filename().string() + ": a line that isn't an invoice");
      }
    }
  }
  std::vector<Invoice> out;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const json& r = rows[i];
    Invoice v;
    v.vendor = field(r, {"vendor", "supplier", "payee", "merchant"});
    v.id = field(r, {"invoice", "invoice_id", "invoice_number", "number", "id"});
    v.currency = field(r, {"currency"});
    v.file = from[i];
    const std::string amount = field(r, {"amount", "total", "net", "amount_total"});
    char* end = nullptr;
    v.amount = std::strtod(amount.c_str(), &end);
    const auto date = parse_day(field(r, {"date", "issued", "invoice_date"}));
    auto ps = parse_day(field(r, {"period_start", "service_start", "from"})), pe = parse_day(field(r, {"period_end", "service_end", "to"}));
    if (v.vendor.empty() || amount.empty() || end == amount.c_str() || (!date && !ps)) {
      skipped.push_back(v.file + ": " + (v.id.empty() ? "an invoice" : v.id) + " without a vendor, an amount or a date");
      continue;
    }
    if (!ps) ps = Day{date->y, date->m, 1};  // no service period: the invoice's month
    if (!pe) pe = Day{ps->y, ps->m, days_in(ps->y, ps->m)};
    v.start = *ps, v.end = *pe;
    out.push_back(v);
  }
  return out;
}

}  // namespace

ojson build_ledger(const LedgerInputs& in) {
  std::vector<std::string> skipped;
  const auto invoices = read_invoices(in.invoices, skipped);
  std::set<std::string> currencies;
  for (const auto& v : invoices)
    if (!v.currency.empty()) currencies.insert(v.currency);
  const std::string oc = in.optum_costs.is_object() ? in.optum_costs.value("currency", "") : "";
  if (!oc.empty()) currencies.insert(oc);
  if (currencies.size() > 1) {
    std::string list;
    for (const auto& c : currencies) list += (list.empty() ? "" : ", ") + c;
    throw IrError("ledger: invoices in more than one currency (" + list + "): convert them first, with the rate and its date as the basis");
  }
  const std::string currency = currencies.empty() ? "" : *currencies.begin();

  // The tools: systems, by vendor name.
  struct Tool {
    std::string name, vendor, retired;  // retired: YYYY-MM-DD or ""
  };
  std::vector<Tool> tools;
  std::map<std::string, std::size_t> by_vendor;
  if (in.deployment.contains("systems"))
    for (const auto& [name, sys] : in.deployment["systems"].items()) {
      Tool t{name, sys.value("vendor", name), sys.value("retired", "")};
      by_vendor[lower(t.vendor)] = tools.size();
      tools.push_back(t);
    }

  // Each invoice spread over its period's days, month by month: tool -> month -> (amount, invoices).
  struct Cell {
    double amount = 0;
    std::set<std::string> from;
  };
  std::map<std::string, std::map<std::string, Cell>> paid;
  std::set<std::string> months, unknown_vendors;
  for (const auto& v : invoices) {
    const auto it = by_vendor.find(lower(v.vendor));
    const std::string tool = it == by_vendor.end() ? v.vendor : tools[it->second].name;
    if (it == by_vendor.end()) unknown_vendors.insert(v.vendor);
    const long a = serial(v.start), b = serial(v.end);
    const long span = std::max(1L, b - a + 1);
    for (Day d = v.start;;) {
      const std::string m = month_of(d);
      const Day last{d.y, d.m, days_in(d.y, d.m)};
      const long upto = std::min(b, serial(last));
      const long n = upto - serial(d) + 1;
      if (n > 0) {
        paid[tool][m].amount += v.amount * static_cast<double>(n) / static_cast<double>(span);
        paid[tool][m].from.insert(v.id.empty() ? v.file : v.id);
        months.insert(m);
      }
      if (upto >= b) break;
      d = Day{d.m == 12 ? d.y + 1 : d.y, d.m == 12 ? 1 : d.m + 1, 1};
    }
  }

  // Baselines: a retired tool's average monthly paid in the months before it went.
  ojson baselines = ojson::array();
  std::map<std::string, double> baseline_of;
  double baseline_total = 0;
  ojson findings = ojson::array();
  for (const auto& t : tools) {
    if (t.retired.empty()) continue;
    const auto r = parse_day(t.retired);
    if (!r) continue;
    const std::string gone = month_of(*r);
    std::vector<std::string> before;
    for (auto it = paid[t.name].rbegin(); it != paid[t.name].rend(); ++it)
      if (it->first < gone && static_cast<int>(before.size()) < in.baseline_months) before.push_back(it->first);
    double sum = 0;
    std::set<std::string> from;
    for (const auto& m : before) sum += paid[t.name][m].amount, from.insert(paid[t.name][m].from.begin(), paid[t.name][m].from.end());
    const double avg = before.empty() ? 0 : sum / static_cast<double>(before.size());
    baseline_of[t.name] = avg;
    baseline_total += avg;
    ojson b = {{"tool", t.name}, {"vendor", t.vendor}, {"retired", t.retired}, {"monthly", money(avg)},
               {"months", static_cast<long long>(before.size())}, {"invoices", std::vector<std::string>(from.begin(), from.end())}};
    b["basis"] = before.empty() ? "no invoices before it was retired: no baseline"
                 : before.size() < 3 ? "invoices (thin: fewer than 3 months)"
                                     : "invoices";
    baselines.push_back(b);
    // Retired but still billed: the subscription wasn't cancelled.
    for (const auto& [m, c] : paid[t.name])
      if (m > gone && c.amount > 0.005)
        findings.push_back({{"finding", "billed after it was retired"}, {"tool", t.name}, {"month", m}, {"amount", money(c.amount)},
                            {"invoices", std::vector<std::string>(c.from.begin(), c.from.end())},
                            {"so", "cancel the subscription; the saving isn't real until the bills stop"}});
  }
  for (const auto& v : unknown_vendors)
    findings.push_back({{"finding", "invoiced by a vendor no system names"}, {"vendor", v},
                        {"so", "a tool nobody declared (discovery), or a system's vendor to set in the deployment"}});

  // Optum's own costs, a month.
  double optum_month = 0;
  ojson optum_lines = ojson::array();
  std::string optum_from;
  if (in.optum_costs.is_object()) {
    for (const auto& l : in.optum_costs.value("lines", json::array())) {
      double v = l.contains("monthly") ? l["monthly"].get<double>() : l.value("hours_per_month", 0.0) * l.value("rate", 0.0);
      optum_month += v;
      optum_lines.push_back({{"item", l.value("item", "?")}, {"monthly", money(v)}, {"basis", l.value("basis", "not given")}});
    }
    if (in.optum_costs.contains("risk_margin")) {
      const auto& rm = in.optum_costs["risk_margin"];
      const double v = optum_month * rm.value("percent", 0.0) / 100.0;
      optum_lines.push_back({{"item", "risk margin (" + rm.dump() + ")"}, {"monthly", money(v)}, {"basis", rm.value("basis", "assumption")}});
      optum_month += v;
    }
    optum_from = in.optum_costs.value("from", "");
  }
  std::string first_retired;
  for (const auto& t : tools)
    if (!t.retired.empty() && (first_retired.empty() || t.retired < first_retired)) first_retired = t.retired;
  if (optum_from.empty() && !first_retired.empty()) optum_from = first_retired.substr(0, 7);

  // The months.
  std::string from = in.from.empty() ? (months.empty() ? "" : *months.begin()) : in.from;
  std::string to = in.to.empty() ? (months.empty() ? "" : *months.rbegin()) : in.to;
  ojson rows = ojson::array();
  double cumulative = 0;
  for (std::string m = from; !m.empty() && m <= to; m = next_month(m)) {
    ojson per = ojson::array();
    double saved = 0, still = 0;
    for (const auto& t : tools) {
      const double now = paid[t.name].count(m) ? paid[t.name][m].amount : 0;
      const bool gone = !t.retired.empty() && m > t.retired.substr(0, 7);
      if (!gone) {
        still += now;
        continue;
      }
      const double s = baseline_of[t.name] - now;
      saved += s;
      per.push_back({{"tool", t.name}, {"before", money(baseline_of[t.name])}, {"now", money(now)}, {"saved", money(s)}});
    }
    const double costs = !optum_from.empty() && m >= optum_from ? optum_month : 0;
    const double net = saved - costs;
    cumulative += net;
    rows.push_back({{"month", m}, {"retired_tools", per}, {"saved", money(saved)}, {"optum_costs", money(costs)}, {"net", money(net)},
                    {"cumulative", money(cumulative)}, {"still_paid_for_kept_tools", money(still)}});
  }

  ojson out = ojson::object();
  out["about"] = "Savings from real invoices: each retired tool's baseline (its average monthly bill before it went) against what is "
                 "billed now, Optum's own costs taken off. Every figure names the invoices it comes from.";
  out["currency"] = currency;
  out["invoices"] = static_cast<long long>(invoices.size());
  out["invoices_skipped"] = skipped;
  out["baselines"] = baselines;
  out["optum_costs"] = {{"monthly", money(optum_month)}, {"from", optum_from}, {"lines", optum_lines}};
  out["months"] = rows;
  out["findings"] = findings;

  // The subscription's price: complexity and size, capped below the old bill.
  if (in.pricing.is_object() && in.pricing.contains("rule")) {
    const json& r = in.pricing["rule"];
    const json& me = in.pricing.value("measures", json::object());
    double quote = r.value("base", 0.0);
    ojson parts = ojson::array();
    static const std::pair<const char*, const char*> kRates[] = {
        {"systems", "per_system"}, {"workflows", "per_workflow"}, {"services", "per_service"}, {"regulated", "per_regulated"}, {"employees", "per_employee"}};
    for (const auto& [k, rate_key] : kRates) {
      const double rate = r.value(rate_key, 0.0);
      const double n = me.value(k, 0.0);
      if (rate && n) parts.push_back({{"measure", k}, {"count", n}, {"rate", rate}, {"monthly", money(rate * n)}}), quote += rate * n;
    }
    const double min_saving = r.value("min_customer_saving", 0.2);
    const double ceiling = baseline_total * (1.0 - min_saving);
    const bool capped = baseline_total > 0 && quote > ceiling;
    const double price = capped ? ceiling : quote;
    out["price"] = {{"monthly", money(price)},
                    {"from_complexity_and_size", money(quote)},
                    {"parts", parts},
                    {"old_bill_monthly", money(baseline_total)},
                    {"ceiling", money(ceiling)},
                    {"capped", capped},
                    {"customer_saves_monthly", money(baseline_total - price)},
                    {"basis", {{"rule", r.value("basis", "not given")}, {"measures", me.value("basis", "not given")}, {"old_bill", "the baselines (invoices)"}}},
                    {"internal", {{"optum_costs_monthly", money(optum_month)}, {"margin_monthly", money(price - optum_month)},
                                  {"note", "for Optum, not the customer's statement"}}}};
    if (baseline_total > 0 && price <= optum_month)
      out["findings"].push_back({{"finding", "the price under the cap doesn't cover Optum's costs"}, {"price", money(price)},
                                 {"optum_costs", money(optum_month)}, {"so", "this engagement loses money as priced: change its scope or don't take it"}});
  }
  return out;
}

std::string ledger_markdown(const ojson& l) {
  std::ostringstream s;
  const std::string cur = l.value("currency", "");
  s << "# Savings ledger\n\n" << l["about"].get<std::string>() << "\n\n## Baselines\n\n| Tool | Retired | Before, a month | Months | Basis |\n|---|---|---|---|---|\n";
  for (const auto& b : l["baselines"])
    s << "| " << b["tool"].get<std::string>() << " | " << b["retired"].get<std::string>() << " | " << b["monthly"].dump() << " " << cur << " | "
      << b["months"].dump() << " | " << b["basis"].get<std::string>() << " |\n";
  s << "\n## Month by month\n\n| Month | Saved | Optum's costs | Net | Cumulative |\n|---|---|---|---|---|\n";
  for (const auto& m : l["months"])
    s << "| " << m["month"].get<std::string>() << " | " << m["saved"].dump() << " | " << m["optum_costs"].dump() << " | " << m["net"].dump() << " | "
      << m["cumulative"].dump() << " |\n";
  s << "\nOptum's costs, a month: " << l["optum_costs"]["monthly"].dump() << " " << cur << " (";
  bool first = true;
  for (const auto& x : l["optum_costs"]["lines"]) {
    s << (first ? "" : "; ") << x["item"].get<std::string>() << " " << x["monthly"].dump() << ", " << x["basis"].get<std::string>();
    first = false;
  }
  s << ").\n";
  if (l.contains("price")) {
    const auto& p = l["price"];
    s << "\n## The subscription\n\n" << p["monthly"].dump() << " " << cur << " a month (from complexity and size: " << p["from_complexity_and_size"].dump()
      << (p["capped"].get<bool>() ? "; capped below the old bill" : "") << "). The old bill: " << p["old_bill_monthly"].dump() << "; the customer saves "
      << p["customer_saves_monthly"].dump() << " a month.\n";
  }
  if (!l["findings"].empty()) {
    s << "\n## Findings\n\n";
    for (const auto& f : l["findings"]) s << "- " << f["finding"].get<std::string>() << ": " << f.dump() << "\n";
  }
  return s.str();
}

}  // namespace optum
