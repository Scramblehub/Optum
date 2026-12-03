// optum discover: the SaaS a company pays for and uses (discover.hpp).
#include "optum/discover.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>

#include "optum/ir.hpp"
#include "tabular.hpp"

namespace optum {
namespace {

using nlohmann::json;
using ojson = nlohmann::ordered_json;
using tabular::field;
using tabular::lower;

double money(double v) { return std::round(v * 100.0) / 100.0; }

// Days since 1970-01-01 for YYYY-MM-DD (or the date part of an ISO time); -1 if it isn't one.
long day_of(const std::string& s) {
  int y = 0, m = 0, d = 0;
  if (std::sscanf(s.c_str(), "%4d-%2d-%2d", &y, &m, &d) != 3 || m < 1 || m > 12 || d < 1 || d > 31) return -1;
  y -= m <= 2;
  const long era = (y >= 0 ? y : y - 399) / 400;
  const long yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

std::string date_of(long days) {
  days += 719468;
  const long era = (days >= 0 ? days : days - 146096) / 146097, doe = days - era * 146097;
  const long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const long mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp + (mp < 10 ? 3 : -9), y = yoe + era * 400 + (m <= 2);
  char b[64];
  std::snprintf(b, sizeof b, "%04ld-%02ld-%02ld", y, m, d);
  return b;
}

std::string words(const std::string& s) {  // letters and digits only, lower case: "HUBSPOT, INC." -> "hubspot inc"
  std::string out;
  for (char c : lower(s)) out += std::isalnum(static_cast<unsigned char>(c)) ? c : ' ';
  return out;
}

struct Vendor {
  std::string name, category;
  std::vector<std::string> domains;
};

}  // namespace

ojson discover(const DiscoverInputs& in) {
  std::vector<Vendor> vendors;
  for (const auto& v : in.catalog.value("vendors", json::array()))
    vendors.push_back({v.value("vendor", ""), v.value("category", ""), v.value("domains", std::vector<std::string>{})});
  // A name (an app, a merchant) or a host to its vendor: a host by its domain, a name by the vendor's
  // name as a whole word in it.
  auto by_host = [&](std::string h) -> const Vendor* {
    h = lower(h);
    for (const auto& v : vendors)
      for (const auto& d : v.domains)
        if (h == d || (h.size() > d.size() && h.compare(h.size() - d.size(), d.size(), d) == 0 && h[h.size() - d.size() - 1] == '.')) return &v;
    return nullptr;
  };
  auto by_name = [&](const std::string& s) -> const Vendor* {
    if (const Vendor* v = by_host(s)) return v;
    const std::string w = " " + words(s) + " ";
    for (const auto& v : vendors) {
      const std::string vn = words(v.name);
      if (!vn.empty() && w.find(" " + vn + " ") != std::string::npos) return &v;
    }
    return nullptr;
  };

  struct Found {
    std::set<std::string> seen_in;
    std::vector<std::pair<long, double>> charges;  // (day, amount)
    std::map<std::string, long> last_seen;           // user -> day (counted, never output)
    std::map<std::string, std::string> team_of;
    std::set<std::string> hosts;
  };
  std::map<std::string, Found> found;
  std::map<std::string, long> unknown_apps, unknown_merchants;
  std::set<std::string> currencies;
  long latest = -1;
  std::size_t skipped = 0;

  for (const auto& f : in.sign_ins)
    for (const auto& r : tabular::read_rows(f, &skipped)) {
      const std::string app = field(r, {"app", "application", "app_name", "target.displayname", "target.display_name", "service", "client_app"});
      const std::string user = field(r, {"user", "email", "user_email", "actor.alternateid", "actor.alternate_id", "userprincipalname", "user_id"});
      const long day = day_of(field(r, {"time", "published", "timestamp", "date", "createddatetime"}));
      if (app.empty() || user.empty() || day < 0) {
        ++skipped;
        continue;
      }
      latest = std::max(latest, day);
      const Vendor* v = by_name(app);
      if (!v) {
        ++unknown_apps[app];
        continue;
      }
      auto& fd = found[v->name];
      fd.seen_in.insert("sign-ins");
      fd.last_seen[user] = std::max(fd.last_seen[user], day);
      const std::string team = field(r, {"team", "department"});
      if (!team.empty()) fd.team_of[user] = team;
    }
  for (const auto& f : in.expenses)
    for (const auto& r : tabular::read_rows(f, &skipped)) {
      const std::string merchant = field(r, {"merchant", "vendor", "supplier", "payee", "description"});
      const std::string amount = field(r, {"amount", "total", "net"});
      const long day = day_of(field(r, {"date", "transaction_date", "posted"}));
      char* end = nullptr;
      const double a = std::strtod(amount.c_str(), &end);
      if (merchant.empty() || amount.empty() || end == amount.c_str() || day < 0) {
        ++skipped;
        continue;
      }
      const std::string cur = field(r, {"currency"});
      if (!cur.empty()) currencies.insert(cur);
      latest = std::max(latest, day);
      const Vendor* v = by_name(merchant);
      if (!v) {
        ++unknown_merchants[merchant];
        continue;
      }
      found[v->name].seen_in.insert("expenses");
      found[v->name].charges.emplace_back(day, a);
    }
  for (const auto& f : in.hosts) {
    std::ifstream hs(f);
    if (!hs) throw IrError(f.string() + ": cannot open");
    std::stringstream ss;
    ss << hs.rdbuf();
    std::vector<std::string> list;
    const json j = json::parse(ss.str(), nullptr, false);
    if (!j.is_discarded()) {  // the observer's destinations.json: per process, its destinations
      std::function<void(const json&)> walk = [&](const json& x) {
        if (x.is_string() && x.get<std::string>().find('.') != std::string::npos) list.push_back(x.get<std::string>());
        else if (x.is_object()) {
          for (const auto& [k, v] : x.items()) {
            if (k == "host" || k == "server_name" || k == "name") walk(v);
            else if (v.is_structured()) walk(v);
          }
        } else if (x.is_array())
          for (const auto& v : x) walk(v);
      };
      walk(j);
    } else {
      std::istringstream lines(ss.str());
      for (std::string l; std::getline(lines, l);)
        if (!l.empty() && l.find_first_not_of(" \t\r") != std::string::npos) list.push_back(l.substr(0, l.find_last_not_of(" \t\r") + 1));
    }
    for (const auto& h : list)
      if (const Vendor* v = by_host(h)) found[v->name].seen_in.insert("egress"), found[v->name].hosts.insert(lower(h));
  }
  // What optum detect found on the person's computer: each tool's last use (its app, not its website)
  // and whether it's installed. One person: "you", counted like a sign-in.
  for (const auto& d : in.detected.is_object() ? in.detected.value("detected", json::array()) : json::array()) {
    const Vendor* v = nullptr;
    for (const auto& x : vendors)
      if (x.name == d.value("vendor", "")) v = &x;
    if (!v) continue;
    auto& fd = found[v->name];
    if (d.value("added", false)) {  // the person's word: they use it now
      fd.seen_in.insert("added by you");
      const long day = !in.as_of.empty() ? day_of(in.as_of) : -1;
      if (day >= 0) fd.last_seen["you"] = day, latest = std::max(latest, day);
      continue;
    }
    if (d.contains("browser") && d["browser"].value("visits", 0) > 0) {
      fd.seen_in.insert("browser history");
      const long day = day_of(d["browser"].value("last_seen", ""));
      if (day >= 0) fd.last_seen["you"] = std::max(fd.last_seen.count("you") ? fd.last_seen["you"] : -1L, day), latest = std::max(latest, day);
    } else if (d.contains("browser")) {
      fd.seen_in.insert("its website, in browser history");
    }
    if (d.contains("installed")) fd.seen_in.insert("installed apps");
  }
  for (const auto& v : in.leave_out) found.erase(v);
  if (currencies.size() > 1) throw IrError("discover: expenses in more than one currency: convert them first, with the rate and its date");
  const long now = !in.as_of.empty() ? day_of(in.as_of) : latest;

  // Declared: the deployment's systems, by vendor (or name).
  std::set<std::string> declared;
  if (in.deployment.contains("systems"))
    for (const auto& [name, sys] : in.deployment["systems"].items())
      if (!sys.contains("retired")) declared.insert(words(sys.value("vendor", name)));

  ojson tools = ojson::array();
  double total = 0, unused_cost = 0;
  long undeclared = 0;
  for (auto& [name, fd] : found) {
    const Vendor* v = nullptr;
    for (const auto& x : vendors)
      if (x.name == name) v = &x;
    ojson t = ojson::object();
    t["vendor"] = name;
    t["category"] = v ? v->category : "";
    // What the audit proposes for its kind of tool (the catalog's categories): build, keep or consolidate.
    {
      const json cats = in.catalog.value("categories", json::object());
      const std::string cat = v ? v->category : "";
      if (!cat.empty() && cats.contains(cat)) {
        t["path"] = cats[cat].value("path", "decide");
        t["path_why"] = cats[cat].value("why", "");
        json detail = cats[cat];  // what to build (records, must do, acceptance) or how to integrate
        detail.erase("path");
        detail.erase("why");
        if (!detail.empty()) t["path_detail"] = ojson::parse(detail.dump());
      } else {
        t["path"] = "decide";
        t["path_why"] = cat.empty() ? "not in the catalog: decide with the person what it's for" : "its category has no path in the catalog";
      }
    }
    t["seen_in"] = std::vector<std::string>(fd.seen_in.begin(), fd.seen_in.end());
    t["declared"] = declared.count(words(name)) > 0;
    if (!t["declared"].get<bool>()) ++undeclared;
    // Cost and cadence, from the charges.
    double monthly = 0;
    if (!fd.charges.empty()) {
      std::sort(fd.charges.begin(), fd.charges.end());
      std::vector<long> gaps;
      for (std::size_t i = 1; i < fd.charges.size(); ++i) gaps.push_back(fd.charges[i].first - fd.charges[i - 1].first);
      std::sort(gaps.begin(), gaps.end());
      const long gap = gaps.empty() ? 0 : gaps[gaps.size() / 2];
      const std::string cadence = gaps.empty() ? "one charge seen" : gap >= 26 && gap <= 35 ? "monthly" : gap >= 350 && gap <= 380 ? "yearly"
                                                                   : gap >= 85 && gap <= 95 ? "quarterly" : "irregular";
      const double last = fd.charges.back().second;
      monthly = cadence == "yearly" ? last / 12 : cadence == "quarterly" ? last / 3 : cadence == "monthly" ? last : 0;
      if (cadence == "irregular") {
        double sum = 0;
        for (const auto& c : fd.charges) sum += c.second;
        const long span = std::max(30L, fd.charges.back().first - fd.charges.front().first + 30);
        monthly = sum * 30.0 / static_cast<double>(span);
      }
      const long every = cadence == "monthly" ? 30 : cadence == "quarterly" ? 91 : cadence == "yearly" ? 365 : 0;
      // One charge can't tell a month's bill from a year's: its monthly cost is left unknown.
      t["cost"] = {{"monthly", cadence == "one charge seen" ? ojson(nullptr) : ojson(money(monthly))}, {"cadence", cadence}, {"charges", static_cast<long long>(fd.charges.size())},
                   {"last_charge", date_of(fd.charges.back().first)},
                   {"next_renewal", every ? ojson(date_of(fd.charges.back().first + every)) : ojson(nullptr)},
                   {"basis", "expenses: " + std::to_string(fd.charges.size()) + " charges; the renewal estimated from their cadence"}};
      total += monthly;
    }
    // Users, counted (never named), and seats.
    if (!fd.last_seen.empty()) {
      long active = 0;
      std::map<std::string, std::pair<long, long>> teams;  // team -> (users, active)
      for (const auto& [u, d] : fd.last_seen) {
        const bool is_active = now >= 0 && now - d <= in.active_days;
        active += is_active;
        std::string team = fd.team_of.count(u) ? fd.team_of[u] : "";
        if (team.empty() && in.people.is_object() && in.people.contains(u) && in.people[u].is_string()) team = in.people[u].get<std::string>();
        auto& tc = teams[team.empty() ? "(no team given)" : team];
        ++tc.first;
        tc.second += is_active;
      }
      ojson by_team = ojson::object();
      for (const auto& [tm, c] : teams) by_team[tm] = {{"users", c.first}, {"active", c.second}};
      t["users"] = {{"seen", static_cast<long long>(fd.last_seen.size())}, {"active", active},
                    {"active_means", "signed in within " + std::to_string(in.active_days) + " days of " + (now >= 0 ? date_of(now) : "?")},
                    {"by_team", by_team}, {"basis", "sign-in logs (people counted, never named)"}};
      const json* seat = nullptr;
      if (in.seats.is_object())
        for (const auto& [k, sv] : in.seats.items())
          if (words(k) == words(name)) seat = &sv;
      if (seat) {
        const long paid = seat->value("paid", 0L);
        const long unused = std::max(0L, paid - active);
        const double per = paid > 0 ? monthly / static_cast<double>(paid) : 0;
        t["seats"] = {{"paid", paid}, {"active", active}, {"unused", unused}, {"unused_monthly", money(per * static_cast<double>(unused))},
                      {"basis", seat->value("basis", "given") + std::string("; a seat's price: the monthly cost over the seats paid")}};
        unused_cost += per * static_cast<double>(unused);
      }
    }
    if (!fd.hosts.empty()) t["hosts"] = std::vector<std::string>(fd.hosts.begin(), fd.hosts.end());
    tools.push_back(t);
  }
  std::stable_sort(tools.begin(), tools.end(), [](const ojson& a, const ojson& b) {
    auto m = [](const ojson& t) { return t.contains("cost") && t["cost"]["monthly"].is_number() ? t["cost"]["monthly"].get<double>() : 0.0; };
    const double x = m(a), y = m(b);
    return x > y;
  });
  ojson unknown = ojson::array();
  for (const auto& [m, n] : unknown_merchants) unknown.push_back({{"merchant", m}, {"charges", n}, {"so", "a vendor not in the catalog, or not software: check"}});
  for (const auto& [a, n] : unknown_apps) unknown.push_back({{"app", a}, {"sign_ins", n}, {"so", "a vendor not in the catalog: check"}});
  ojson out = ojson::object();
  out["about"] = "The SaaS found in what the company already has (sign-ins, expenses, egress, seats), declared or not; people counted, never named.";
  out["as_of"] = now >= 0 ? ojson(date_of(now)) : ojson(nullptr);
  out["currency"] = currencies.empty() ? "" : *currencies.begin();
  out["summary"] = {{"tools", static_cast<long long>(tools.size())}, {"undeclared", undeclared}, {"monthly_spend", money(total)},
                    {"unused_seats_monthly", money(unused_cost)}, {"rows_skipped", static_cast<long long>(skipped)}};
  out["tools"] = tools;
  out["unknown"] = unknown;
  return out;
}

std::string discover_markdown(const ojson& r) {
  std::ostringstream s;
  const auto& sm = r["summary"];
  const std::string cur = r.value("currency", "");
  s << "# SaaS discovered\n\n" << r["about"].get<std::string>() << "\n\n" << sm["tools"].dump() << " tools, " << sm["undeclared"].dump()
    << " not declared; " << sm["monthly_spend"].dump() << " " << cur << " a month; unused seats " << sm["unused_seats_monthly"].dump() << " " << cur
    << " a month.\n\n| Tool | Declared | Seen in | Monthly | Cadence | Next renewal | Users (active) | Unused seats |\n|---|---|---|---|---|---|---|---|\n";
  for (const auto& t : r["tools"]) {
    std::string seen;
    for (const auto& x : t["seen_in"]) seen += (seen.empty() ? "" : ", ") + x.get<std::string>();
    s << "| " << t["vendor"].get<std::string>() << " | " << (t["declared"].get<bool>() ? "yes" : "**no**") << " | " << seen << " | "
      << (t.contains("cost") && t["cost"]["monthly"].is_number() ? t["cost"]["monthly"].dump() : "–") << " | " << (t.contains("cost") ? t["cost"]["cadence"].get<std::string>() : "–") << " | "
      << (t.contains("cost") && !t["cost"]["next_renewal"].is_null() ? t["cost"]["next_renewal"].get<std::string>() : "–") << " | "
      << (t.contains("users") ? t["users"]["seen"].dump() + " (" + t["users"]["active"].dump() + ")" : "–") << " | "
      << (t.contains("seats") ? t["seats"]["unused"].dump() + " of " + t["seats"]["paid"].dump() : "–") << " |\n";
  }
  if (!r["unknown"].empty()) {
    s << "\nTo check (no vendor in the catalog):\n\n";
    for (const auto& u : r["unknown"]) s << "- " << (u.contains("merchant") ? u["merchant"].get<std::string>() : u["app"].get<std::string>()) << "\n";
  }
  return s.str();
}

}  // namespace optum
