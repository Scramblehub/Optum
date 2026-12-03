#pragma once
// The activity logs a brief attaches for the person's AI (optum audit-report -f ai): what was used, and
// when, at two levels, as CSV.
//   apps.csv   high level: each application's sessions, from recordings (a tool's calls from one client,
//              a gap of more than 30 minutes starting a new session; the end includes the last call's
//              duration) and from sign-ins (one row each, no duration known). Columns: app, source, who,
//              start, end, duration_s, events. People in sign-ins are "person 1", "person 2"..., never named.
//              And optum detect's sessions: the browser history of the person running it, as "you".
//   calls.csv  low level: every recorded call, in time order. Columns: at, app, client, method, operation
//              (the path templated, so no id or query value), status, duration_ms, process (the program's
//              file name, when the kernel observer recorded it: never its folder, which can hold a username).
// Recordings come from load_recordings, so the terms have already withheld what may not be observed.

#include <filesystem>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct ActivityLogInputs {
  const std::map<std::string, std::vector<nlohmann::json>>* by_tool = nullptr;  // load_recordings' result (optional)
  std::vector<std::filesystem::path> sign_ins;                                  // sign-in exports (CSV or JSON lines)
  double session_gap_seconds = 1800;
  // optum detect's sessions (each: vendor, start, end, seconds, visits, browser): the person's own use, from
  // their browser history, as source "browser history", who "you".
  nlohmann::json browser_sessions;
  std::map<std::string, std::string> names;  // a recorded system's name -> its vendor's (the deployment's "vendor"), so both logs agree
};

struct ActivityLogs {
  std::string apps_csv, calls_csv;
  long long apps_rows = 0, calls_rows = 0;
};

ActivityLogs activity_logs(const ActivityLogInputs& in);

}  // namespace optum
