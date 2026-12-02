// optum monitors: proposed monitors with their evidence (monitors.hpp).
#include "optum/monitors.hpp"

#include <cmath>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "optum/ir.hpp"

namespace optum {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using ojson = nlohmann::ordered_json;

json read_json(const fs::path& p) {
  std::ifstream f(p);
  if (!f) throw IrError(p.string() + ": cannot open");
  json j = json::parse(f, nullptr, false);
  if (j.is_discarded()) throw IrError(p.string() + ": not JSON");
  return j;
}

std::string pct(double x) {
  std::ostringstream s;
  s << std::round(x * 1000.0) / 10.0 << "%";
  return s.str();
}

std::string num(double x) {
  std::ostringstream s;
  s << x;
  return s.str();
}

}  // namespace

ojson monitors(const MonitorsInputs& in) {
  ojson out_services = ojson::array();
  for (const auto& dir : in.services) {
    const json plan = read_json(dir / "plan.json");
    const json answers = fs::exists(dir / "answers.json") ? read_json(dir / "answers.json") : json::object();
    const std::string svc = answers.value("service", dir.filename().string());
    // The operations it calls, per kept system.
    std::map<std::string, std::set<std::string>> ops;
    for (const auto& st : plan.value("steps", json::array())) ops[st.value("system", "")].insert(st.value("operation", ""));
    if (answers.contains("case_read")) {
      const json& cr = answers["case_read"];
      ops[cr.value("system", "")].insert("GET " + cr.value("path", ""));
    }
    ops.erase("");
    ojson list = ojson::array();
    const std::string sel = "service=\"" + svc + "\"";
    for (const auto& [system, names] : ops) {
      const fs::path spec_file = in.specs / (system + ".spec.json");
      long long calls = 0, errors = 0;
      double p95 = 0;
      std::vector<std::string> matched;
      if (!in.specs.empty() && fs::exists(spec_file)) {
        const json spec = read_json(spec_file);
        const json sops = spec.value("operations", json::object());  // kept: items() is a view of it
        for (const auto& [key, o] : sops.items()) {
          bool hit = names.count(key) > 0;
          for (const auto& n : names) hit = hit || key.rfind(n + " ", 0) == 0;  // "POST /graphql mutation x" under "POST /graphql"
          if (!hit) continue;
          matched.push_back(key);
          const json statuses = o.value("statuses", json::object());
          for (const auto& [st, n] : statuses.items()) {
            calls += n.get<long long>();
            if (st.empty() || (st[0] != '2' && st[0] != '3')) errors += n.get<long long>();
          }
          if (o.contains("duration_ms")) p95 = std::max(p95, o["duration_ms"].value("p95", 0.0));
        }
      }
      const std::string opsel = sel + ",operation=~\"" + system + " .*\"";
      if (calls > 0) {
        const double rate = static_cast<double>(errors) / static_cast<double>(calls);
        const double thr = std::max(0.01, 2 * rate);
        list.push_back({{"name", svc + ": " + system + " errors"}, {"kind", "alert"},
                        {"expr", "sum(rate(optum_call_errors_total{" + opsel + "}[15m])) / sum(rate(optum_calls_total{" + opsel + "}[15m])) > " + num(std::round(thr * 10000) / 10000)},
                        {"for", "10m"}, {"threshold", pct(thr)},
                        {"evidence", std::to_string(errors) + " of " + std::to_string(calls) + " recorded calls failed (" + pct(rate) + "), on " +
                                         std::to_string(matched.size()) + " operation(s): twice that, at least 1%"}});
      } else {
        list.push_back({{"name", svc + ": " + system + " errors"}, {"kind", "alert"},
                        {"expr", "sum(rate(optum_call_errors_total{" + opsel + "}[15m])) / sum(rate(optum_calls_total{" + opsel + "}[15m])) > 0.01"},
                        {"for", "10m"}, {"threshold", "1%"},
                        {"evidence", "no recorded calls to compare with (give --specs): 1%, a default to set from the first weeks"}});
      }
      if (p95 > 0)
        list.push_back({{"name", svc + ": " + system + " slow"}, {"kind", "alert"},
                        {"expr", "sum(rate(optum_call_seconds_total{" + opsel + "}[15m])) / sum(rate(optum_calls_total{" + opsel + "}[15m])) > " + num(p95 / 1000.0)},
                        {"for", "15m"}, {"threshold", num(p95) + " ms"},
                        {"evidence", "the recorded p95 of its operations: the mean above it is slower than 95% of recorded calls"}});
    }
    list.push_back({{"name", svc + ": cases failing"}, {"kind", "alert"},
                    {"expr", "increase(optum_cases_total{" + sel + ",outcome=\"failed\"}[15m]) > 3"}, {"for", "0m"}, {"threshold", "more than 3 in 15 minutes"},
                    {"evidence", "a failed case is released for the sender's retry: one is noise, a run of them is a fault (the audit keeps why)"}});
    list.push_back({{"name", svc + ": claims stuck"}, {"kind", "alert"},
                    {"expr", "increase(optum_cases_total{" + sel + ",outcome=\"busy\"}[30m]) > 5"}, {"for", "0m"}, {"threshold", "more than 5 in 30 minutes"},
                    {"evidence", "a busy claim means another worker holds the case; again and again, the claim is stuck past its lease"}});
    list.push_back({{"name", svc + ": not ready"}, {"kind", "probe"}, {"target", "GET /ready"}, {"for", "5m"},
                    {"evidence", "/ready checks the store and each kept system's address; 503 names what isn't ready"}});
    list.push_back({{"name", svc + ": audit chain"}, {"kind", "scheduled check"}, {"command", "optum audit verify AUDIT_LOG"}, {"every", "1d"},
                    {"evidence", "an audit chain that doesn't verify has been edited or cut"}});
    for (const auto& [system, names] : ops)
      list.push_back({{"name", svc + ": " + system + " contract"}, {"kind", "scheduled check"},
                      {"command", "optum check-requests " + system + ".spec.json --openapi NEXT_VERSION.json"}, {"every", "on each new version"},
                      {"evidence", "a kept system answering in, or refusing, a shape its contract doesn't have"}});
    out_services.push_back({{"service", svc}, {"monitors", list}});
  }
  return {{"status", "proposed: the customer chooses which to run, sets the thresholds and owns the alerts"}, {"services", out_services}};
}

std::string monitors_markdown(const ojson& m) {
  std::ostringstream s;
  s << "# Proposed monitors\n\n**" << m["status"].get<std::string>() << ".**\n";
  for (const auto& sv : m["services"]) {
    s << "\n## " << sv["service"].get<std::string>() << "\n\n| Monitor | Kind | Threshold | Evidence |\n|---|---|---|---|\n";
    for (const auto& x : sv["monitors"])
      s << "| " << x["name"].get<std::string>() << " | " << x["kind"].get<std::string>() << " | " << x.value("threshold", x.value("every", x.value("for", "")))
        << " | " << x["evidence"].get<std::string>() << " |\n";
  }
  return s.str();
}

std::string monitors_prometheus(const ojson& m) {
  std::ostringstream s;
  s << "# Proposed by optum monitors: " << m["status"].get<std::string>() << ".\n# Probes and scheduled checks aren't Prometheus rules: see the JSON or markdown.\ngroups:\n";
  for (const auto& sv : m["services"]) {
    s << "  - name: optum-" << sv["service"].get<std::string>() << "\n    rules:\n";
    for (const auto& x : sv["monitors"]) {
      if (x["kind"] != "alert") continue;
      std::string alert;
      for (char c : x["name"].get<std::string>()) alert += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
      s << "      - alert: " << alert << "\n        expr: " << json(x["expr"].get<std::string>()).dump() << "\n        for: " << x["for"].get<std::string>()
        << "\n        annotations:\n          summary: " << json(x["name"].get<std::string>()).dump() << "\n          evidence: "
        << json(x["evidence"].get<std::string>()).dump() << "\n";
    }
  }
  return s.str();
}

}  // namespace optum
