// The activity logs: applications and their sessions, and every call (activity_log.hpp).
#include "optum/activity_log.hpp"

#include <algorithm>
#include <string>
#include <cstdlib>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <tuple>

#include "path_template.hpp"
#include "tabular.hpp"

namespace optum {
namespace {

using nlohmann::json;

// Seconds since 1970 (UTC) from an ISO 8601 time: YYYY-MM-DD, then optionally T or a space and
// hh:mm[:ss[.fff]], then optionally Z or an offset (+hh:mm, +hhmm, +hh) that is applied. -1 for anything
// else: a day that doesn't exist, a time out of range, or text left over.
double seconds_of(const std::string& t) {
  int y = 0, mo = 0, d = 0, h = 0, mi = 0, used = 0;
  double sec = 0;
  if (std::sscanf(t.c_str(), "%4d-%2d-%2d%n", &y, &mo, &d, &used) != 3 || used != 10) return -1;
  static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
  if (mo < 1 || mo > 12 || d < 1 || d > days[mo - 1] + (mo == 2 && leap)) return -1;
  std::size_t p = 10;
  double offset = 0;
  if (p < t.size()) {
    if (t[p] != 'T' && t[p] != ' ') return -1;
    int n = 0;
    if (std::sscanf(t.c_str() + p + 1, "%2d:%2d%n", &h, &mi, &n) != 2 || n != 5) return -1;
    p += 1 + static_cast<std::size_t>(n);
    if (p < t.size() && t[p] == ':') {
      std::size_t q = p + 1;
      while (q < t.size() && (std::isdigit(static_cast<unsigned char>(t[q])) || t[q] == '.')) ++q;
      if (q == p + 1) return -1;
      char* end = nullptr;
      const std::string s = t.substr(p + 1, q - p - 1);
      sec = std::strtod(s.c_str(), &end);
      if (end != s.c_str() + s.size()) return -1;
      p = q;
    }
    if (h > 23 || mi > 59 || !(sec >= 0 && sec < 61)) return -1;
    if (p < t.size()) {
      if (t[p] == 'Z' && p + 1 == t.size()) {
        p = t.size();
      } else if (t[p] == '+' || t[p] == '-') {
        const std::string z = t.substr(p + 1);
        int oh = 0, om = 0;
        if (z.size() == 5 && z[2] == ':' && std::sscanf(z.c_str(), "%2d:%2d", &oh, &om) == 2) {
        } else if (z.size() == 4 && std::all_of(z.begin(), z.end(), ::isdigit)) {
          oh = std::stoi(z.substr(0, 2)), om = std::stoi(z.substr(2));
        } else if (z.size() == 2 && std::all_of(z.begin(), z.end(), ::isdigit)) {
          oh = std::stoi(z);
        } else {
          return -1;
        }
        if (oh > 14 || om > 59) return -1;
        offset = (t[p] == '-' ? -1.0 : 1.0) * (oh * 3600.0 + om * 60.0);
        p = t.size();
      } else {
        return -1;
      }
    }
  }
  y -= mo <= 2;
  const long long era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
  const long long doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return static_cast<double>(era * 146097 + doe - 719468) * 86400.0 + h * 3600.0 + mi * 60.0 + sec - offset;
}

std::string iso(double secs) {
  const long long ms_all = std::llround(secs * 1000.0);
  long long days = ms_all / 86400000, ms = ms_all % 86400000;
  if (ms < 0) ms += 86400000, --days;
  days += 719468;
  const long long era = (days >= 0 ? days : days - 146096) / 146097, doe = days - era * 146097;
  const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const long long mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9, y = yoe + era * 400 + (m <= 2);
  char buf[128];
  std::snprintf(buf, sizeof buf, "%04lld-%02lld-%02lldT%02lld:%02lld:%02lld.%03lldZ", y, m, d, ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
  return buf;
}

std::string cell(const std::string& s) {  // RFC 4180: quoted when it holds a comma, a quote or a line break
  if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
  std::string out = "\"";
  for (char c : s) out += c == '"' ? std::string("\"\"") : std::string(1, c);
  return out + "\"";
}

std::string text(const json& v) { return v.is_string() ? v.get<std::string>() : v.is_null() ? std::string() : v.dump(); }

std::string number(double v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.3f", v);
  std::string s = buf;
  while (s.back() == '0') s.pop_back();
  if (s.back() == '.') s.pop_back();
  return s;
}

}  // namespace

ActivityLogs activity_logs(const ActivityLogInputs& in) {
  ActivityLogs out;
  struct AppRow {
    double start, end;
    std::string app, source, who, duration;
    long long events;
  };
  std::vector<AppRow> apps;
  struct Call {
    double at;
    std::string line;
  };
  std::vector<Call> calls;

  if (in.by_tool)
    for (const auto& [system, recs] : *in.by_tool) {
      const auto nm = in.names.find(system);
      const std::string tool = nm == in.names.end() ? system : nm->second;
      // Calls by client, in time order, for the sessions; every call for the low-level log.
      std::map<std::string, std::vector<std::pair<double, double>>> by_client;  // client -> (start, end)
      for (const auto& r : recs) {
        const double at = seconds_of(text(r.value("started", json())));
        if (at < 0) continue;
        const double ms = r.contains("duration_ms") && r["duration_ms"].is_number() ? r["duration_ms"].get<double>() : 0;
        const std::string client = text(r.value("client", json()));
        by_client[client].emplace_back(at, at + ms / 1000.0);
        std::string path = text(r.value("path", json()));
        path = path.substr(0, path.find('?'));
        const json& resp = r.value("response", json::object());
        const std::string status = resp.is_object() && resp.contains("status") ? text(resp["status"]) : "";
        std::string process;
        if (r.contains("process") && r["process"].is_object())
          process = std::filesystem::path(text(r["process"].value("binary", json()))).filename().string();
        calls.push_back({at, cell(iso(at)) + "," + cell(tool) + "," + cell(client) + "," + cell(text(r.value("method", json()))) + "," +
                                 cell(path.empty() ? "" : template_path(path)) + "," + cell(status) + "," + (ms > 0 ? number(ms) : "") + "," + cell(process)});
      }
      for (auto& [client, xs] : by_client) {
        std::sort(xs.begin(), xs.end());
        for (std::size_t i = 0; i < xs.size();) {
          double start = xs[i].first, end = xs[i].second;
          long long n = 0;
          std::size_t j = i;
          for (; j < xs.size() && (j == i || xs[j].first - end <= in.session_gap_seconds); ++j) end = std::max(end, xs[j].second), ++n;
          apps.push_back({start, end, tool, "recordings", client, number(end - start), n});
          i = j;
        }
      }
    }

  std::map<std::string, int> people;  // identity -> "person N", in order of first appearance
  for (const auto& f : in.sign_ins)
    for (const auto& r : tabular::read_rows(f)) {
      const std::string app = tabular::field(r, {"app", "application", "app_name", "target.displayname", "target.display_name", "service", "client_app"});
      const std::string user = tabular::field(r, {"user", "email", "user_email", "actor.alternateid", "actor.alternate_id", "userprincipalname", "user_id"});
      const double at = seconds_of(tabular::field(r, {"time", "published", "timestamp", "date", "createddatetime"}));
      if (app.empty() || at < 0) continue;
      std::string who;
      if (!user.empty()) {
        const auto it = people.try_emplace(tabular::lower(user), static_cast<int>(people.size()) + 1).first;
        who = "person " + std::to_string(it->second);
      }
      apps.push_back({at, at, app, "sign-ins", who, "", 1});
    }

  if (in.browser_sessions.is_array())
    for (const auto& s : in.browser_sessions) {
      const double start = seconds_of(text(s.value("start", json()))), end = seconds_of(text(s.value("end", json())));
      if (start < 0) continue;
      const long long n = s.contains("visits") && s["visits"].is_number_integer() ? s["visits"].get<long long>() : 1;
      apps.push_back({start, end < start ? start : end, text(s.value("vendor", json())), "browser history", "you",
                      number((end < start ? start : end) - start), n});
    }

  std::stable_sort(apps.begin(), apps.end(), [](const AppRow& a, const AppRow& b) { return std::tie(a.start, a.app) < std::tie(b.start, b.app); });
  out.apps_csv = "app,source,who,start,end,duration_s,events\n";
  for (const auto& a : apps)
    out.apps_csv += cell(a.app) + "," + a.source + "," + cell(a.who) + "," + iso(a.start) + "," + iso(a.end) + "," + a.duration + "," + std::to_string(a.events) + "\n";
  out.apps_rows = static_cast<long long>(apps.size());

  std::stable_sort(calls.begin(), calls.end(), [](const Call& a, const Call& b) { return a.at < b.at; });
  out.calls_csv = "at,app,client,method,operation,status,duration_ms,process\n";
  for (const auto& c : calls) out.calls_csv += c.line + "\n";
  out.calls_rows = static_cast<long long>(calls.size());
  return out;
}

}  // namespace optum
