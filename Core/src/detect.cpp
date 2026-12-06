// optum detect: the software a person uses, from their own computer (detect.hpp).
#include "optum/detect.hpp"
#include "optum/text.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <tuple>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>

#ifndef _WIN32
#include <stdlib.h>  // mkdtemp
#endif
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace optum {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using ojson = nlohmann::ordered_json;

long long days_from_civil(long long y, long long m, long long d) {
  y -= m <= 2;
  const long long era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
  const long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

std::string iso(double secs, bool date_only = false) {
  const long long s_all = static_cast<long long>(std::floor(secs));
  long long days = s_all / 86400, s = s_all % 86400;
  if (s < 0) s += 86400, --days;
  days += 719468;
  const long long era = (days >= 0 ? days : days - 146096) / 146097, doe = days - era * 146097;
  const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const long long mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9, y = yoe + era * 400 + (m <= 2);
  char buf[128];
  if (date_only) std::snprintf(buf, sizeof buf, "%04lld-%02lld-%02lld", y, m, d);
  else std::snprintf(buf, sizeof buf, "%04lld-%02lld-%02lldT%02lld:%02lld:%02lldZ", y, m, d, s / 3600, s / 60 % 60, s % 60);
  return buf;
}

// The host of an http(s) address, lower case; the rest of the address is never kept.
std::string host_of(const char* url) {
  if (!url) return "";
  std::string u(url);
  const auto p = u.find("://");
  if (p == std::string::npos) return "";
  const std::string scheme = lower(u.substr(0, p));
  if (scheme != "http" && scheme != "https") return "";
  std::string rest = u.substr(p + 3, 300);
  rest = rest.substr(0, rest.find_first_of("/?#"));
  if (const auto at = rest.rfind('@'); at != std::string::npos) rest = rest.substr(at + 1);
  rest = rest.substr(0, rest.find(':'));
  return lower(rest);
}

struct Vendor {
  std::string name, category;
  std::vector<std::string> domains, apps, app_hosts;  // app_hosts: where the product itself is used (else its website)
  bool apps_given = false;
};

bool host_under(const std::string& h, const std::string& d) {
  return h == d || (h.size() > d.size() && h.compare(h.size() - d.size(), d.size(), d) == 0 && h[h.size() - d.size() - 1] == '.');
}

std::string env(const char* k) {
  const char* v = std::getenv(k);
  return v ? std::string(v) : std::string();
}

// The browser a history file belongs to, by its path; and its profile's folder name.
std::string browser_of(const fs::path& p) {
  const std::string s = lower(p.generic_string());
  if (s.find("librewolf") != std::string::npos) return "LibreWolf";
  if (s.find("/.zen/") != std::string::npos || s.find("/zen/") != std::string::npos || s.find("zen_browser") != std::string::npos) return "Zen";
  if (s.find("floorp") != std::string::npos) return "Floorp";
  if (s.find("bravesoftware") != std::string::npos) return "Brave";
  if (s.find("edge") != std::string::npos) return "Edge";
  if (s.find("vivaldi") != std::string::npos) return "Vivaldi";
  if (s.find("opera") != std::string::npos) return "Opera";
  if (s.find("chromium") != std::string::npos) return "Chromium";
  if (s.find("chrome") != std::string::npos) return "Chrome";
  if (s.find("firefox") != std::string::npos || p.filename() == "places.sqlite") return "Firefox";
  return "a browser";
}

// Each profile folder under root holding `file`; and those one level down in a "Profiles" folder, where
// some browsers and setups keep them.
void profiles(const fs::path& root, const char* file, std::vector<fs::path>& out) {
  std::error_code ec;
  for (const fs::path& dir : {root, root / "Profiles"}) {
    if (!fs::is_directory(dir, ec)) continue;
    for (const auto& e : fs::directory_iterator(dir, ec))
      if (e.is_directory(ec) && fs::exists(e.path() / file, ec)) out.push_back(e.path() / file);
  }
}

std::vector<fs::path> usual_history_files() {
  std::vector<fs::path> out;
#ifdef _WIN32
  const fs::path local = env("LOCALAPPDATA"), roaming = env("APPDATA");
  if (!local.empty())
    for (const char* d : {"Google/Chrome/User Data", "Google/Chrome Beta/User Data", "Chromium/User Data", "Microsoft/Edge/User Data",
                          "BraveSoftware/Brave-Browser/User Data", "Vivaldi/User Data"})
      profiles(local / d, "History", out);
  if (!roaming.empty()) {
    profiles(roaming / "Opera Software", "History", out);
    for (const char* d : {"Mozilla/Firefox", "librewolf", "zen", "Floorp"}) profiles(roaming / d, "places.sqlite", out);
  }
#else
  const fs::path home = env("HOME");
  if (home.empty()) return out;
  for (const char* d : {".config/google-chrome", ".config/google-chrome-beta", ".config/chromium", ".config/microsoft-edge",
                        ".config/BraveSoftware/Brave-Browser", ".config/vivaldi", ".config/opera", "snap/chromium/common/chromium",
                        ".var/app/com.google.Chrome/config/google-chrome", ".var/app/com.brave.Browser/config/BraveSoftware/Brave-Browser",
                        ".var/app/com.microsoft.Edge/config/microsoft-edge", ".var/app/org.chromium.Chromium/config/chromium"})
    profiles(home / d, "History", out);
  // Firefox and the browsers built on it: the classic ~/.mozilla, the newer XDG ~/.config/mozilla, snap and
  // Flatpak, LibreWolf, Zen and Floorp.
  for (const char* d : {".mozilla/firefox", ".config/mozilla/firefox", "snap/firefox/common/.mozilla/firefox",
                        ".var/app/org.mozilla.firefox/.mozilla/firefox", ".var/app/org.mozilla.firefox/.config/mozilla/firefox",
                        ".librewolf", ".config/librewolf/librewolf", ".var/app/io.gitlab.librewolf-community/.librewolf",
                        ".zen", ".config/zen", ".var/app/app.zen_browser.zen/.zen", ".floorp", ".var/app/one.ablaze.floorp/.floorp"})
    profiles(home / d, "places.sqlite", out);
#endif
  return out;
}

struct Visit {
  double at, seconds;
  std::string host;
};

// Reads one history file's visits since `since` (seconds since 1970): a copy, read and deleted.
// A new, private folder for the copy: created exclusively, never an existing path (a symlink planted
// under the name is refused, not followed). Linux: mkdtemp (owner-only). Windows: a directory create that
// fails if the name exists, in the user's own temporary folder. Empty path if none could be made.
fs::path private_temp_dir() {
  std::error_code ec;
  const fs::path base = fs::temp_directory_path(ec);
  if (ec) return {};
#ifdef _WIN32
  std::random_device rd;
  for (int attempt = 0; attempt < 16; ++attempt) {
    const fs::path p = base / ("optum-detect-" + std::to_string(rd()) + std::to_string(rd()));
    if (CreateDirectoryW(p.wstring().c_str(), nullptr)) return p;
    if (GetLastError() != ERROR_ALREADY_EXISTS) return {};
  }
  return {};
#else
  std::string tmpl = (base / "optum-detect-XXXXXX").string();
  if (!::mkdtemp(tmpl.data())) return {};
  return tmpl;
#endif
}

std::vector<Visit> read_history(const fs::path& file, double since, std::string& error) {
  std::vector<Visit> out;
  std::error_code ec;
  const fs::path tmp = private_temp_dir();
  if (tmp.empty()) {
    error = "no private temporary folder to copy it to";
    return out;
  }
  const fs::path copy = tmp / "history.sqlite";
  fs::copy_file(file, copy, fs::copy_options::overwrite_existing, ec);
  if (ec) {
    error = "couldn't copy it (" + ec.message() + ")";
    fs::remove_all(tmp, ec);
    return out;
  }
  // Recent visits can still be in the write-ahead log: a sidecar that's there but won't copy makes the read
  // incomplete, so it's an error, not a quiet partial history.
  for (const char* side : {"-wal", "-journal"}) {
    const fs::path s = file.string() + side;
    std::error_code side_ec;
    if (!fs::exists(s, side_ec)) continue;
    fs::copy_file(s, copy.string() + side, fs::copy_options::overwrite_existing, side_ec);
    if (side_ec) {
      error = std::string("couldn't copy its ") + side + " file (" + side_ec.message() + "): the history read would be missing recent visits";
      fs::remove_all(tmp, ec);
      return out;
    }
  }
  sqlite3* db = nullptr;
  const bool firefox = file.filename() == "places.sqlite";
  if (sqlite3_open_v2(copy.string().c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
    error = "not a readable history file";
  } else {
    // Chromium: microseconds since 1601; Firefox: microseconds since 1970. Firefox keeps no duration.
    const char* sql = firefox ? "SELECT p.url, v.visit_date, 0 FROM moz_historyvisits v JOIN moz_places p ON p.id = v.place_id WHERE v.visit_date > ?1"
                              : "SELECT u.url, v.visit_time, v.visit_duration FROM visits v JOIN urls u ON u.id = v.url WHERE v.visit_time > ?1";
    const double offset = firefox ? 0.0 : 11644473600.0;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) != SQLITE_OK) {
      error = std::string("not a history file this version reads (") + sqlite3_errmsg(db) + ")";
    } else {
      int rc = sqlite3_bind_int64(st, 1, static_cast<sqlite3_int64>((since + offset) * 1e6));
      while (rc == SQLITE_OK || rc == SQLITE_ROW) {
        rc = sqlite3_step(st);
        if (rc != SQLITE_ROW) break;
        const std::string host = host_of(reinterpret_cast<const char*>(sqlite3_column_text(st, 0)));
        if (host.empty()) continue;
        const double at = static_cast<double>(sqlite3_column_int64(st, 1)) / 1e6 - offset;
        // A tab left open isn't time on the tool: a visit counts for an hour at most.
        const double secs = std::min(3600.0, std::max(0.0, static_cast<double>(sqlite3_column_int64(st, 2)) / 1e6));
        out.push_back({at, secs, host});
      }
      // Only the end of the rows is the end: any other result (a damaged file, an I/O error) is reported,
      // and what was read before it isn't passed off as the whole history.
      if (rc != SQLITE_DONE) {
        error = std::string("the history couldn't be read to the end (") + sqlite3_errmsg(db) + ")";
        out.clear();
      }
      sqlite3_finalize(st);
    }
  }
  if (db) sqlite3_close(db);
  fs::remove_all(tmp, ec);
  return out;
}

std::vector<std::string> usual_app_names(std::vector<std::string>& where) {
  std::vector<std::string> names;
#ifdef _WIN32
  where.push_back("the installed programs (registry)");
  for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER})
    for (const wchar_t* key : {L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall"}) {
      HKEY h;
      if (RegOpenKeyExW(root, key, 0, KEY_READ, &h) != ERROR_SUCCESS) continue;
      wchar_t sub[256];
      for (DWORD i = 0;; ++i) {
        DWORD n = 256;
        if (RegEnumKeyExW(h, i, sub, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        wchar_t name[512];
        DWORD size = sizeof name, type = 0;
        if (RegGetValueW(h, sub, L"DisplayName", RRF_RT_REG_SZ, &type, name, &size) == ERROR_SUCCESS) {
          const int len = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
          std::string utf8(len > 0 ? len - 1 : 0, '\0');
          if (len > 1) WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8.data(), len, nullptr, nullptr);
          names.push_back(utf8);
        }
      }
      RegCloseKey(h);
    }
#else
  const std::string home = env("HOME");
  for (const std::string& d : {std::string("/usr/share/applications"), std::string("/usr/local/share/applications"),
                              std::string("/var/lib/flatpak/exports/share/applications"), std::string("/var/lib/snapd/desktop/applications"),
                              home.empty() ? std::string() : home + "/.local/share/applications",
                              home.empty() ? std::string() : home + "/.local/share/flatpak/exports/share/applications"})
    if (!d.empty() && fs::is_directory(d)) where.push_back(d);
#endif
  return names;
}

std::vector<std::string> desktop_names(const std::vector<fs::path>& dirs) {
  std::vector<std::string> names;
  std::error_code ec;
  for (const auto& d : dirs)
    for (const auto& e : fs::directory_iterator(d, ec)) {
      if (e.path().extension() != ".desktop") continue;
      std::ifstream f(e.path());
      bool entry = false;
      for (std::string l; std::getline(f, l);) {
        if (!l.empty() && l[0] == '[') entry = l.rfind("[Desktop Entry]", 0) == 0;
        if (entry && l.rfind("Name=", 0) == 0) {
          names.push_back(l.substr(5));
          break;
        }
      }
    }
  return names;
}

bool whole_word(const std::string& hay, const std::string& needle) {
  const std::string h = lower(hay), n = lower(needle);
  if (n.empty()) return false;
  for (std::size_t p = h.find(n); p != std::string::npos; p = h.find(n, p + 1)) {
    const bool before = p == 0 || !std::isalnum(static_cast<unsigned char>(h[p - 1]));
    const bool after = p + n.size() >= h.size() || !std::isalnum(static_cast<unsigned char>(h[p + n.size()]));
    if (before && after) return true;
  }
  return false;
}

}  // namespace

ojson detect(const DetectInputs& in) {
  std::vector<Vendor> vendors;
  for (const auto& v : in.catalog.value("vendors", json::array())) {
    Vendor x{v.value("vendor", ""), v.value("category", ""), v.value("domains", std::vector<std::string>{}), {},
             v.value("app_hosts", std::vector<std::string>{}), v.contains("apps")};
    x.apps = x.apps_given ? v["apps"].get<std::vector<std::string>>() : std::vector<std::string>{x.name};
    vendors.push_back(std::move(x));
  }
  const json cats = in.catalog.value("categories", json::object());
  auto vendor_of_host = [&](const std::string& h) -> const Vendor* {
    for (const auto& v : vendors)
      for (const auto& d : v.domains)
        if (host_under(h, d)) return &v;
    return nullptr;
  };
  // A visit to where the product is used (its app hosts), or to its website (docs, pricing, sign-up).
  // A vendor with no app hosts listed: every visit counts as use.
  auto in_app = [](const Vendor& v, const std::string& h) {
    if (v.app_hosts.empty()) return true;
    for (const auto& a : v.app_hosts)
      if (host_under(h, a)) return true;
    return false;
  };

  double now = static_cast<double>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  if (!in.as_of.empty()) {
    int y = 0, m = 0, d = 0;
    if (std::sscanf(in.as_of.c_str(), "%d-%d-%d", &y, &m, &d) == 3) now = static_cast<double>(days_from_civil(y, m, d) + 1) * 86400.0 - 1;
  }
  const double since = now - in.days * 86400.0;

  struct Found {
    long long visits = 0, site_visits = 0;
    bool app_hosts_known = false;
    double seconds = 0, first = 1e18, last = -1;
    std::set<std::string> days, hosts, browsers, apps;
    std::vector<std::pair<double, double>> at;  // (start, seconds) per visit
    std::map<double, std::string> browser_at;
  };
  std::map<std::string, Found> found;
  ojson sources = ojson::array();
  long long unmatched = 0;

  if (in.browsers) {
    const auto files = in.history_files.empty() ? usual_history_files() : in.history_files;
    for (const auto& f : files) {
      std::string error;
      const auto visits = read_history(f, since, error);
      const std::string browser = browser_of(f);
      ojson s = {{"kind", "browser history"}, {"browser", browser}, {"profile", f.parent_path().filename().string()}};
      if (!error.empty()) {
        s["error"] = error;
        sources.push_back(s);
        continue;
      }
      long long matched = 0;
      for (const auto& v : visits) {
        if (v.at > now) continue;
        const Vendor* vd = vendor_of_host(v.host);
        if (!vd) {
          ++unmatched;
          continue;
        }
        ++matched;
        auto& fd = found[vd->name];
        fd.app_hosts_known = !vd->app_hosts.empty();
        if (!in_app(*vd, v.host)) {  // its website: counted, not use
          ++fd.site_visits;
          fd.browsers.insert(browser);
          continue;
        }
        ++fd.visits;
        fd.seconds += v.seconds;
        fd.first = std::min(fd.first, v.at);
        fd.last = std::max(fd.last, v.at);
        fd.days.insert(iso(v.at, true));
        fd.hosts.insert(v.host);
        fd.browsers.insert(browser);
        fd.at.emplace_back(v.at, v.seconds);
        fd.browser_at[v.at] = browser;
      }
      s["visits_read"] = static_cast<long long>(visits.size());
      s["matched"] = matched;
      sources.push_back(s);
    }
    if (files.empty()) sources.push_back({{"kind", "browser history"}, {"error", "no browser history found in the usual places"}});
  }

  if (in.apps) {
    std::vector<std::string> where;
    std::vector<std::string> names;
    if (in.app_dirs.empty()) {
      names = usual_app_names(where);
#ifndef _WIN32
      std::vector<fs::path> dirs(where.begin(), where.end());
      names = desktop_names(dirs);
#endif
    } else {
      for (const auto& d : in.app_dirs) where.push_back(d.string());
      names = desktop_names(in.app_dirs);
    }
    long long matched = 0;
    auto vendor_of_app = [&](const std::string& n) -> const Vendor* {
      for (const auto& v : vendors)
        for (const auto& a : v.apps)
          if (whole_word(n, a)) return &v;
      return nullptr;
    };
    for (const auto& n : names)
      if (const Vendor* v = vendor_of_app(n)) {
        found[v->name].apps.insert(n);
        ++matched;
      }
    sources.push_back({{"kind", "installed apps"}, {"apps_read", static_cast<long long>(names.size())}, {"matched", matched}});
  }

  ojson detected = ojson::array(), sessions = ojson::array();
  std::vector<std::pair<std::string, const Found*>> order;
  for (const auto& [name, fd] : found) order.emplace_back(name, &fd);
  std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) {
    if (a.second->visits != b.second->visits) return a.second->visits > b.second->visits;
    if (a.second->apps.size() != b.second->apps.size()) return a.second->apps.size() > b.second->apps.size();
    return a.second->site_visits > b.second->site_visits;
  });
  for (const auto& [name, fdp] : order) {
    const Found& fd = *fdp;
    const Vendor* v = nullptr;
    for (const auto& x : vendors)
      if (x.name == name) v = &x;
    ojson d = {{"vendor", name}, {"category", v ? v->category : ""}};
    const std::string cat = v ? v->category : "";
    d["path"] = cats.contains(cat) ? cats[cat].value("path", "decide") : "decide";
    d["path_why"] = cats.contains(cat) ? cats[cat].value("why", "") : "";
    std::vector<std::string> evidence;
    if (fd.visits > 0 || fd.site_visits > 0) {
      d["browser"] = {{"visits", fd.visits}, {"website_visits", fd.site_visits}, {"app_hosts_known", fd.app_hosts_known},
                      {"browsers", std::vector<std::string>(fd.browsers.begin(), fd.browsers.end())}};
    }
    if (fd.visits > 0) {
      d["browser"].update(ojson{ {"days", static_cast<long long>(fd.days.size())}, {"first_seen", iso(fd.first, true)},
                      {"last_seen", iso(fd.last, true)}, {"seconds", std::llround(fd.seconds)},
                      {"hosts", std::vector<std::string>(fd.hosts.begin(), fd.hosts.end())}});
      evidence.push_back(std::to_string(fd.visits) + " visit" + (fd.visits == 1 ? "" : "s") + (fd.app_hosts_known ? " to the app" : "") + " on " + std::to_string(fd.days.size()) + " day" +
                         (fd.days.size() == 1 ? "" : "s") + " in the last " + std::to_string(in.days) + " days, last on " + iso(fd.last, true));
      if (fd.seconds >= 360) {
        char hours[32];
        std::snprintf(hours, sizeof hours, "%.1f", fd.seconds / 3600.0);
        evidence.push_back(std::string("about ") + hours + " hours on it");
      }
    }
    if (fd.site_visits > 0)
      evidence.push_back(std::string(fd.visits == 0 ? "only " : "") + "visited its website " + std::to_string(fd.site_visits) + " time" +
                         (fd.site_visits == 1 ? "" : "s") + (fd.visits == 0 ? " (never signed in to the app)" : ""));
    d["used"] = fd.visits > 0 || !fd.apps.empty();
    if (!fd.apps.empty()) {
      d["installed"] = std::vector<std::string>(fd.apps.begin(), fd.apps.end());
      evidence.push_back("installed: " + *fd.apps.begin() + (fd.apps.size() > 1 ? " and " + std::to_string(fd.apps.size() - 1) + " more" : ""));
    }
    std::string ev;
    for (const auto& e : evidence) ev += (ev.empty() ? "" : "; ") + e;
    d["evidence"] = ev;
    detected.push_back(d);
    // Sessions: visits within 30 minutes of the last one's end are one sitting.
    auto at = fd.at;
    std::sort(at.begin(), at.end());
    for (std::size_t i = 0; i < at.size();) {
      double start = at[i].first, end = at[i].first + at[i].second;
      long long n = 0;
      std::size_t j = i;
      for (; j < at.size() && (j == i || at[j].first - end <= 1800); ++j) end = std::max(end, at[j].first + at[j].second), ++n;
      sessions.push_back({{"vendor", name}, {"start", iso(start)}, {"end", iso(end)}, {"seconds", std::llround(end - start)}, {"visits", n},
                          {"browser", fd.browser_at.at(at[i].first)}});
      i = j;
    }
  }
  std::stable_sort(sessions.begin(), sessions.end(), [](const ojson& a, const ojson& b) { return a["start"].get<std::string>() < b["start"].get<std::string>(); });

  // Switching between tools: every visit to a known tool, in time order. A visit to another tool within five
  // minutes of the last one's end is a switch; A, then B, then A again, each within five minutes, is a
  // back-and-forth (often copying from one into the other), timed from going to B to being back in A (A's tab
  // often stays open meanwhile, so its visit overlaps). Counted by pair of tools: which and when only.
  struct Hop {
    long long switches = 0, back = 0;
    double back_seconds = 0;
    std::set<std::string> days;
  };
  std::vector<std::tuple<double, double, const std::string*>> all;
  for (const auto& [name, fd] : found)
    for (const auto& [at, secs] : fd.at) all.emplace_back(at, secs, &name);
  std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return std::get<0>(a) < std::get<0>(b); });
  const auto gap = [&](std::size_t i) { return std::get<0>(all[i]) - (std::get<0>(all[i - 1]) + std::get<1>(all[i - 1])); };
  const auto same = [&](std::size_t i, std::size_t j) { return *std::get<2>(all[i]) == *std::get<2>(all[j]); };
  std::map<std::pair<std::string, std::string>, Hop> hops;
  for (std::size_t i = 1; i < all.size(); ++i) {
    if (same(i, i - 1) || gap(i) > 300) continue;
    const std::string &a = *std::get<2>(all[i - 1]), &b = *std::get<2>(all[i]);
    Hop& h = hops[std::minmax(a, b)];
    ++h.switches;
    h.days.insert(iso(std::get<0>(all[i]), true));
    if (i >= 2 && same(i, i - 2) && gap(i - 1) <= 300) {
      ++h.back;
      h.back_seconds += std::max(0.0, std::get<0>(all[i]) - std::get<0>(all[i - 1]));
    }
  }
  ojson switches = ojson::array();
  for (const auto& [pair, h] : hops)
    switches.push_back({{"a", pair.first}, {"b", pair.second}, {"switches", h.switches}, {"days", static_cast<long long>(h.days.size())},
                        {"back_and_forth", h.back}, {"back_and_forth_seconds", std::llround(h.back_seconds)}});
  std::stable_sort(switches.begin(), switches.end(), [](const ojson& a, const ojson& b) { return a["switches"].get<long long>() > b["switches"].get<long long>(); });

  ojson out = ojson::object();
  out["about"] = "Software found on this computer: browser history (hosts and times only) and installed apps, matched to the vendor catalog. "
                 "Read here; nothing was sent anywhere. Sites that aren't a catalog vendor are only counted.";
  out["as_of"] = iso(now, true);
  out["window_days"] = in.days;
  out["sources"] = sources;
  out["detected"] = detected;
  out["unmatched_visits"] = unmatched;
  out["sessions"] = sessions;
  out["switches"] = switches;
  return out;
}

std::string detect_markdown(const ojson& r) {
  std::ostringstream s;
  s << "# Software found on this computer\n\nAs of " << r["as_of"].get<std::string>() << ", the last " << r["window_days"].dump()
    << " days. Read here; nothing was sent anywhere.\n\n| Tool | Category | Proposed | Evidence |\n|---|---|---|---|\n";
  for (const auto& d : r["detected"])
    s << "| " << d["vendor"].get<std::string>() << " | " << d["category"].get<std::string>() << " | " << d["path"].get<std::string>() << " | "
      << d["evidence"].get<std::string>() << " |\n";
  s << "\nSources:\n\n";
  for (const auto& x : r["sources"]) {
    s << "- " << x["kind"].get<std::string>();
    if (x.contains("browser")) s << ", " << x["browser"].get<std::string>() << " (" << x.value("profile", "") << ")";
    if (x.contains("error")) s << ": " << x["error"].get<std::string>();
    else if (x.contains("visits_read")) s << ": " << x["visits_read"].dump() << " visits read, " << x["matched"].dump() << " to known tools";
    else if (x.contains("apps_read")) s << ": " << x["apps_read"].dump() << " apps, " << x["matched"].dump() << " known tools";
    s << "\n";
  }
  s << "\n" << r["unmatched_visits"].dump() << " visits to sites that aren't known tools were counted and not kept.\n";
  return s.str();
}

}  // namespace optum
