#include "optum/console.hpp"

#include <chrono>
#include <ctime>
#include <fstream>

#include "optum/audit.hpp"
#include "optum/ir.hpp"

namespace optum {

extern const std::string_view kConsoleHtml;

namespace {

using ojson = nlohmann::ordered_json;

std::string now_utc() {
  const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M UTC", &tm);
  return buf;
}

ojson read_json(const std::filesystem::path& p) {
  std::ifstream in(p);
  if (!in) throw IrError(p.string() + ": cannot open");
  try {
    return ojson::parse(in);
  } catch (const ojson::exception& e) {
    throw IrError(p.string() + ": invalid JSON: " + e.what());
  }
}

}  // namespace

std::string console_page(const ConsoleInputs& in) {
  ojson data = ojson::object();
  data["model"] = in.model;
  data["generated"] = now_utc();
  if (!in.stage_state.empty()) data["stage"] = read_json(in.stage_state);
  if (!in.audit_log.empty()) {
    const AuditCheck c = audit_verify(in.audit_log);
    ojson a = ojson::object();
    a["ok"] = c.ok;
    a["entries"] = c.entries;
    a["head"] = c.head;
    if (!c.ok) a["problem"] = c.problem;
    ojson events = ojson::array();
    std::ifstream log(in.audit_log);
    for (std::string line; std::getline(log, line);) {
      try {
        events.push_back(ojson::parse(line));
      } catch (const ojson::exception&) {
        events.push_back({{"action", "unreadable line"}});
      }
    }
    a["events"] = events;
    data["audit"] = a;
  }
  if (!in.cost.empty()) data["cost"] = read_json(in.cost);
  if (!in.replays.empty()) {
    ojson reps = ojson::array();
    for (const auto& r : in.replays) reps.push_back(read_json(r));
    data["replays"] = reps;
  }
  if (!in.generated.empty()) {
    ojson gens = ojson::array();
    for (const auto& g : in.generated) {
      ojson e = ojson::object();
      e["plan"] = read_json(g / "plan.json");
      if (std::filesystem::exists(g / "answers.json")) e["answers"] = read_json(g / "answers.json");
      // Who approved, from the generated code's header (written by optum generate).
      std::ifstream svc(g / "service.py");
      std::string line;
      while (std::getline(svc, line) && line.starts_with("#")) {
        if (line.starts_with("# Plan: ")) {
          e["hash"] = line.substr(8, line.find(' ', 8) - 8);
          const auto by = line.find("approved by ");
          if (by != std::string::npos) {
            const std::string who = line.substr(by + 12, line.find(" (audit:") - by - 12);
            const auto andp = who.find(" and ");
            e["approved_by"] = {who.substr(0, andp), andp == std::string::npos ? "" : who.substr(andp + 5)};
          }
        }
        if (line.find("TEST BENCH") != std::string::npos) e["test_bench"] = true;
      }
      gens.push_back(e);
    }
    data["replacements"] = gens;
  }
  // Embedded in <script type="application/json">: every "<" is escaped, so no label from the
  // analysed company's code or traffic can close the script element.
  std::string json = data.dump(-1, ' ', false, ojson::error_handler_t::replace);
  std::string safe;
  safe.reserve(json.size());
  for (const char ch : json) {
    if (ch == '<') safe += "\\u003c";
    else safe += ch;
  }
  std::string page(kConsoleHtml);
  const std::string marker = "/*OPTUM_DATA*/";
  const auto at = page.find(marker);
  if (at == std::string::npos) throw IrError("console template: data marker missing");
  page.replace(at, marker.size(), safe);
  return page;
}

}  // namespace optum
