#include "optum/simplicity.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#include "optum/ir.hpp"
#include "optum/model.hpp"
#include "optum/retention.hpp"

namespace optum {
namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;
namespace fs = std::filesystem;

ojson inputs_json(const std::set<std::string>& paths) {
  ojson out = ojson::array();
  for (const auto& p : paths) out.push_back({{"path", p}, {"hash", content_hash(p)}});
  return out;
}

std::vector<std::string> sorted(const std::set<std::string>& s) { return {s.begin(), s.end()}; }

std::string join(const std::vector<std::string>& v, const std::string& sep) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i) out += (i ? sep : "") + v[i];
  return out;
}

std::string trim(const std::string& s) {
  const auto a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

std::string lower(std::string s) {
  for (auto& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return s;
}

// ------------------------------------------------------------------------------- deployment

struct DeclaredSystem {
  bool has_subscription = false;  // the field is there at all
  bool subscription = false;
  std::string retired;            // a date, "yes" when given as true, empty when not retired
};

struct Declared {
  std::map<std::string, DeclaredSystem> systems;
  std::map<std::string, std::vector<std::string>> runs;  // client -> unit patterns
};

Declared read_deployment(const fs::path& p) {
  std::ifstream in(p);
  if (!in) throw IrError(p.string() + ": cannot open");
  json j;
  try {
    j = json::parse(in);
  } catch (const json::exception& e) {
    throw IrError(p.string() + ": invalid JSON: " + e.what());
  }
  Declared d;
  if (j.contains("systems") && j["systems"].is_object()) {
    for (const auto& [name, s] : j["systems"].items()) {
      DeclaredSystem ds;
      if (s.is_object() && s.contains("subscription") && !s["subscription"].is_null()) {
        if (!s["subscription"].is_boolean()) throw IrError("deployment: systems." + name + ".subscription must be true or false");
        ds.has_subscription = true;
        ds.subscription = s["subscription"].get<bool>();
      }
      if (s.is_object() && s.contains("retired") && !s["retired"].is_null() && s["retired"] != false) {
        const json& r = s["retired"];
        if (r.is_boolean()) ds.retired = "yes";
        else if (r.is_string() && parse_iso_time(r.get<std::string>())) ds.retired = r.get<std::string>();
        else throw IrError("deployment: systems." + name + ".retired must be a date (\"2026-11-20\") or true");
      }
      d.systems[name] = ds;
    }
  }
  if (j.contains("runs") && j["runs"].is_object()) {
    for (const auto& [client, units] : j["runs"].items()) {
      if (!units.is_array()) continue;  // build_model reports a malformed runs list
      for (const auto& u : units) {
        if (u.is_string()) d.runs[client].push_back(u.get<std::string>());
      }
    }
  }
  return d;
}

bool matches(const std::string& pattern, const std::string& unit) {
  if (!pattern.empty() && pattern.back() == '*') return unit.starts_with(pattern.substr(0, pattern.size() - 1));
  return pattern == unit;
}

// ------------------------------------------------------------------------------- recordings

bool is_harness(const json& r) {
  const auto it = r.find("harness");
  if (it == r.end() || it->is_null()) return false;
  if (it->is_boolean()) return it->get<bool>();
  if (it->is_string()) return !it->get_ref<const std::string&>().empty();
  return true;
}

template <class F>
void each_record(const fs::path& dir, F&& visit) {
  if (!fs::is_directory(dir)) throw IrError(dir.string() + ": not a folder of recordings");
  std::vector<fs::path> files;
  for (const auto& e : fs::directory_iterator(dir)) {
    if (e.is_regular_file() && e.path().extension() == ".jsonl") files.push_back(e.path());
  }
  std::sort(files.begin(), files.end());
  for (const auto& f : files) {
    std::ifstream in(f);
    if (!in) throw IrError(f.string() + ": cannot open");
    std::string line;
    std::size_t lineno = 0;
    while (std::getline(in, line)) {
      ++lineno;
      if (line.find_first_not_of(" \t\r\n") == std::string::npos) continue;
      json r;
      try {
        r = json::parse(line);
      } catch (const json::exception& e) {
        throw IrError(f.string() + ":" + std::to_string(lineno) + ": invalid JSON: " + e.what());
      }
      if (!r.is_object() || !r.contains("tool") || !r["tool"].is_string()) {
        throw IrError(f.string() + ":" + std::to_string(lineno) + ": a recording needs a \"tool\"");
      }
      visit(r, f);
    }
  }
}

const json& body_of(const json& r, const char* side) {
  static const json none;
  if (!r.contains(side) || !r[side].is_object() || !r[side].contains("body")) return none;
  return r[side]["body"];
}

// A field that holds an email address, by its name: the name, letters and digits only, ends in
// "email" or "emailaddress" (email, billing.email, receipt_email, emailAddress). Settings such as
// emailMessageMaxSize or outboundEmailFromName don't.
bool email_field(const std::string& key) {
  std::string n;
  for (char ch : key) {
    if (std::isalnum(static_cast<unsigned char>(ch))) n += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return n.ends_with("email") || n.ends_with("emailaddress");
}

// local@domain.tld: one @, something before it, a dot inside the domain, no spaces.
bool email_shaped(const std::string& v) {
  const auto at = v.find('@');
  if (at == std::string::npos || at == 0 || v.find('@', at + 1) != std::string::npos) return false;
  const std::string domain = v.substr(at + 1);
  const auto dot = domain.find('.');
  if (dot == std::string::npos || dot == 0 || domain.back() == '.') return false;
  return std::none_of(v.begin(), v.end(), [](char ch) { return std::isspace(static_cast<unsigned char>(ch)); });
}

// Every string value under a field that holds an email address. An array keeps its parent's name
// (emails: ["a@x", ...]); values inside lists of lists (search domains: ["email", "=", x]) are
// under the list's name, so a lookup's argument isn't counted.
void email_values(const json& v, const std::string& key, const std::function<void(const std::string&)>& found, int depth = 0) {
  if (depth > 16) return;
  if (v.is_object()) {
    for (const auto& [k, x] : v.items()) email_values(x, k, found, depth + 1);
  } else if (v.is_array()) {
    for (const auto& x : v) email_values(x, key, found, depth + 1);
  } else if (v.is_string() && email_field(key)) {
    found(v.get<std::string>());
  }
}

bool success(const json& r) {
  if (!r.contains("response") || !r["response"].is_object()) return false;
  const json& st = r["response"].value("status", json());
  return st.is_number_integer() && st.get<long long>() >= 200 && st.get<long long>() < 300;
}

// The request carries a record for the system to keep: a write (POST, PUT, PATCH), and for a
// JSON-RPC call (Odoo) only create and write; searches and reads only look a person up.
bool stores_request(const json& r) {
  const std::string method = r.value("method", "");
  if (method != "POST" && method != "PUT" && method != "PATCH") return false;
  const json& body = body_of(r, "request");
  if (body.is_object() && body.contains("params") && body["params"].is_object()) {
    const json& p = body["params"];
    if (p.contains("args") && p["args"].is_array()) {
      if (p.value("service", "") != "object" || p["args"].size() < 5 || !p["args"][4].is_string()) return false;
      const std::string m = p["args"][4].get<std::string>();
      return m == "create" || m == "write";
    }
  }
  return true;
}

// ------------------------------------------------------------------------------------ lines

enum class Lang { Python, CLike, Hash, Other };

Lang language_of(const fs::path& p) {
  static const std::set<std::string> clike = {".js", ".mjs", ".cjs", ".jsx", ".ts", ".tsx", ".c", ".h", ".cc", ".cpp",
                                              ".hpp", ".cxx", ".java", ".go", ".cs", ".rs", ".swift", ".kt", ".scala"};
  static const std::set<std::string> hash = {".sh", ".bash", ".rb", ".pl", ".r", ".yaml", ".yml", ".toml"};
  const std::string ext = lower(p.extension().string());
  if (ext == ".py") return Lang::Python;
  if (clike.count(ext)) return Lang::CLike;
  if (hash.count(ext)) return Lang::Hash;
  return Lang::Other;
}

std::size_t count_of(const std::string& s, const std::string& what) {
  std::size_t n = 0;
  for (auto pos = s.find(what); pos != std::string::npos; pos = s.find(what, pos + what.size())) ++n;
  return n;
}

// ------------------------------------------------------------------------------------ figures

ojson figure(const std::string& name, const ojson& value, const std::string& unit, const std::set<std::string>& evidence,
             const std::string& block, const std::set<std::string>& inputs) {
  ojson f = ojson::object();
  f["name"] = name;
  f["value"] = value;
  f["unit"] = unit;
  f["evidence"] = sorted(evidence);
  f["details"] = block;
  f["inputs"] = inputs_json(inputs);
  return f;
}

std::string number_text(const ojson& v) {
  if (v.is_null()) return "n/a";
  if (v.is_number_float()) {
    const double d = v.get<double>();
    if (d == std::floor(d)) return std::to_string(static_cast<long long>(d));
    std::ostringstream s;
    s << d;
    return s.str();
  }
  return v.dump();
}

}  // namespace

LineCount count_lines(const fs::path& file) {
  LineCount c;
  const Lang lang = language_of(file);
  c.language = lang == Lang::Python ? "python" : lang == Lang::CLike ? "c-like" : lang == Lang::Hash ? "hash" : "other";
  std::ifstream in(file);
  if (!in) throw IrError(file.string() + ": cannot open");
  std::string raw;
  bool in_block = false;        // C-like: inside /* ... */
  std::string open_string;      // Python: the triple quote of an open string
  bool string_is_comment = false;  // Python: that string stands as a statement (a docstring)
  while (std::getline(in, raw)) {
    const std::string line = trim(raw);
    if (lang == Lang::Python && !open_string.empty()) {
      (string_is_comment ? c.comment : c.code)++;
      if (line.find(open_string) != std::string::npos) open_string.clear();
      continue;
    }
    if (lang == Lang::CLike && in_block) {
      const auto end = line.find("*/");
      if (end == std::string::npos) {
        ++c.comment;
        continue;
      }
      in_block = false;
      const std::string rest = trim(line.substr(end + 2));
      (rest.empty() || rest.starts_with("//") ? c.comment : c.code)++;
      if (rest.find("/*") != std::string::npos && rest.find("*/", rest.find("/*")) == std::string::npos) in_block = true;
      continue;
    }
    if (line.empty()) {
      ++c.blank;
      continue;
    }
    switch (lang) {
      case Lang::Python: {
        std::string body = line;
        std::size_t prefix = 0;  // r"""..., b'''..., f"""...
        while (prefix < body.size() && prefix < 2 && std::isalpha(static_cast<unsigned char>(body[prefix]))) ++prefix;
        const std::string after = body.substr(prefix);
        const bool docstring = after.starts_with("\"\"\"") || after.starts_with("'''");
        if (line.starts_with("#")) {
          ++c.comment;
        } else if (docstring) {
          ++c.comment;
          const std::string q = after.substr(0, 3);
          if (count_of(after, q) < 2) {
            open_string = q;
            string_is_comment = true;
          }
        } else {
          ++c.code;
          for (const std::string q : {"\"\"\"", "'''"}) {
            if (count_of(line, q) % 2 == 1) {
              open_string = q;
              string_is_comment = false;
              break;
            }
          }
        }
        break;
      }
      case Lang::CLike:
        if (line.starts_with("//")) {
          ++c.comment;
        } else if (line.starts_with("/*")) {
          const auto end = line.find("*/", 2);
          if (end == std::string::npos) {
            in_block = true;
            ++c.comment;
          } else {
            const std::string rest = trim(line.substr(end + 2));
            (rest.empty() || rest.starts_with("//") ? c.comment : c.code)++;
          }
        } else {
          ++c.code;
          const auto open = line.rfind("/*");
          if (open != std::string::npos && line.find("*/", open) == std::string::npos) in_block = true;
        }
        break;
      case Lang::Hash:
        (line.starts_with("#") ? c.comment : c.code)++;
        break;
      case Lang::Other:
        ++c.code;
        break;
    }
  }
  return c;
}

ojson build_simplicity(const SimplicityInputs& in) {
  const Declared dep = read_deployment(in.deployment);
  const bool have_recordings = !in.recordings.empty();
  const std::string dep_path = in.deployment.string();

  // ----------------------------------------------------------- one pass over the recordings
  struct ToolSeen {
    long long calls = 0, harness = 0, inbound = 0;  // inbound: requests carrying data (POST, PUT, PATCH)
    long long outbound = 0;                          // calls it made to others (recorded with it as the client)
    std::set<std::string> clients;
    std::string file;
  };
  std::map<std::string, ToolSeen> tools;
  // identity space -> tool -> people; a space is the pseudonymisation key ("pseudonymised:<key id>"),
  // or "unmarked" for records that don't say (values as recorded).
  std::map<std::string, std::map<std::string, std::set<std::string>>> people;
  std::map<std::string, std::map<std::string, std::set<std::string>>> people_company;  // seen outside the harness
  std::map<std::string, long long> withheld, values_seen;                               // per tool
  std::set<std::string> people_files;
  if (have_recordings) {
    each_record(in.recordings, [&](const json& r, const fs::path& f) {
      const std::string tool = r["tool"].get<std::string>();
      ToolSeen& t = tools[tool];
      t.file = f.string();
      const bool harness = is_harness(r);
      if (harness) {
        ++t.harness;
      } else {
        ++t.calls;
        const json& cl = r.value("client", json());
        const std::string client = cl.is_string() ? cl.get<std::string>() : "unknown";
        t.clients.insert(client);
        if (client != tool) ++tools[client].outbound;
        const std::string method = r.value("method", "");
        if (method == "POST" || method == "PUT" || method == "PATCH") ++t.inbound;
      }
      if (!success(r)) return;
      const json& marker = r.value("personal", json());
      std::string space = marker.is_string() ? marker.get<std::string>() : "unmarked";
      if (space == "withheld") space = "unmarked";  // its values are all [personal]: counted as withheld below
      auto seen = [&](const std::string& raw) {
        const std::string v = lower(trim(raw));
        if (v == "[personal]") {
          ++withheld[tool];
          people_files.insert(f.string());
          return;
        }
        if (!email_shaped(v)) return;
        ++values_seen[tool];
        people[space][tool].insert(v);
        if (!harness) people_company[space][tool].insert(v);
        people_files.insert(f.string());
      };
      email_values(body_of(r, "response"), "", seen);
      if (stores_request(r)) email_values(body_of(r, "request"), "", seen);
    });
  }

  ojson out = ojson::object();
  out["rules"] = kSimplicityRules;
  out["window"] = in.window;
  ojson figures = ojson::array();

  // ------------------------------------------------------------------ services paid for
  {
    ojson block = ojson::object();
    bool any_declared = false;
    ojson paid = ojson::array(), unused = ojson::array(), retired = ojson::array(), not_declared = ojson::array();
    std::set<std::string> inputs = {dep_path};
    long long n_paid = 0, n_unused = 0;
    for (const auto& [name, s] : dep.systems) {
      any_declared |= s.has_subscription;
      const auto tit = tools.find(name);
      const ToolSeen* seen = tit == tools.end() ? nullptr : &tit->second;
      if (seen && !seen->file.empty()) inputs.insert(seen->file);
      if (!s.retired.empty()) {
        ojson r = ojson::object();
        r["system"] = name;
        r["since"] = s.retired;
        r["subscription"] = s.subscription;
        if (have_recordings) {
          r["calls_in_window"] = seen ? seen->calls : 0;
          r["calls_made_in_window"] = seen ? seen->outbound : 0;
        }
        if (seen && (seen->calls || seen->outbound)) r["warning"] = "declared retired, but used in the recorded window";
        retired.push_back(r);
        continue;
      }
      if (!s.subscription) continue;
      ++n_paid;
      ojson p = ojson::object();
      p["system"] = name;
      if (!have_recordings) {
        p["used"] = nullptr;
      } else {
        const bool used = seen && (seen->calls > 0 || seen->outbound > 0);
        p["used"] = used;
        p["calls"] = seen ? seen->calls : 0;
        p["calls_made"] = seen ? seen->outbound : 0;
        if (seen && !seen->clients.empty()) p["clients"] = sorted(seen->clients);
        if (!used) {
          ++n_unused;
          ojson u = ojson::object();
          u["system"] = name;
          u["why"] = !seen || seen->file.empty()
                         ? "no recorded calls to or from it in the window: not used, or not behind the recording proxy"
                         : "only Optum's own harness called it (" + std::to_string(seen->harness) + " calls), and it called nothing";
          unused.push_back(u);
        }
      }
      paid.push_back(p);
    }
    for (const auto& [tool, seen] : tools) {
      if (!dep.systems.count(tool) && seen.calls && !seen.file.empty()) {
        not_declared.push_back({{"system", tool}, {"calls", seen.calls}});
        inputs.insert(seen.file);
      }
    }
    block["value"] = any_declared ? ojson(n_paid) : ojson();
    block["evidence"] = have_recordings ? std::vector<std::string>{"declared", "observed"} : std::vector<std::string>{"declared"};
    block["rule"] = "systems the deployment declares with \"subscription\": true and no \"retired\" date; each is used "
                    "if, in the recorded window, anything other than Optum's harness called it, or it called another "
                    "system itself (recorded as the client of the call: the proxy names the calling container)";
    if (!any_declared) block["note"] = "the deployment declares no subscriptions: add \"subscription\": true to the systems paid for";
    block["paid"] = paid;
    block["paid_but_unused"] = unused;
    block["retired"] = retired;
    block["used_but_not_declared"] = not_declared;
    std::vector<std::string> declared_names;
    for (const auto& [name, s] : dep.systems) declared_names.push_back(name);
    block["declared_systems"] = declared_names;
    block["inputs"] = inputs_json(inputs);
    out["services_paid_for"] = block;
    figures.push_back(figure("services paid for", block["value"], "systems", {"declared"}, "services_paid_for", {dep_path}));
    if (have_recordings) {
      figures.push_back(figure("services paid for but unused", any_declared ? ojson(n_unused) : ojson(), "systems",
                               {"declared", "observed"}, "services_paid_for", inputs));
    }
  }

  // ------------------------------------------------------------ places a customer is kept
  if (have_recordings) {
    ojson block = ojson::object();
    std::string main;
    std::size_t best = 0;
    for (const auto& [space, by_tool] : people) {
      std::size_t n = 0;
      for (const auto& [t, ps] : by_tool) n += ps.size();
      if (n > best) {
        best = n;
        main = space;
      }
    }
    std::map<std::string, std::set<std::string>> kept_in;  // person -> tools
    ojson by_system = ojson::object();
    if (!main.empty()) {
      for (const auto& [tool, ps] : people[main]) {
        by_system[tool] = static_cast<long long>(ps.size());
        for (const auto& p : ps) kept_in[p].insert(tool);
      }
    }
    std::vector<long long> ks;
    std::map<long long, long long> dist;
    for (const auto& [p, ts] : kept_in) {
      ks.push_back(static_cast<long long>(ts.size()));
      ++dist[static_cast<long long>(ts.size())];
    }
    std::sort(ks.begin(), ks.end());
    ojson median, max;
    if (!ks.empty()) {
      const std::size_t mid = ks.size() / 2;
      median = ks.size() % 2 ? ojson(ks[mid]) : ojson(static_cast<double>(ks[mid - 1] + ks[mid]) / 2.0);
      if (median.is_number_float() && median.get<double>() == std::floor(median.get<double>())) median = static_cast<long long>(median.get<double>());
      max = ks.back();
    }
    long long several = 0;
    for (const auto& [k, n] : dist) several += k > 1 ? n : 0;
    ojson distribution = ojson::object();
    for (const auto& [k, n] : dist) distribution[std::to_string(k)] = n;
    ojson overlap = ojson::array();
    if (!main.empty()) {
      const auto& by_tool = people[main];
      for (auto a = by_tool.begin(); a != by_tool.end(); ++a) {
        for (auto b = std::next(a); b != by_tool.end(); ++b) {
          long long shared = 0;
          for (const auto& p : a->second) shared += b->second.count(p) ? 1 : 0;
          if (shared) overlap.push_back({{"systems", {a->first, b->first}}, {"people", shared}});
        }
      }
    }
    ojson harness_only = ojson::object();
    if (!main.empty()) {
      for (const auto& [tool, ps] : people[main]) {
        long long n = 0;
        const auto& company = people_company[main][tool];
        for (const auto& p : ps) n += company.count(p) ? 0 : 1;
        if (n) harness_only[tool] = n;
      }
    }
    ojson other = ojson::array();
    for (const auto& [space, by_tool] : people) {
      if (space == main) continue;
      std::set<std::string> all;
      ojson bs = ojson::object();
      for (const auto& [tool, ps] : by_tool) {
        bs[tool] = static_cast<long long>(ps.size());
        all.insert(ps.begin(), ps.end());
      }
      other.push_back({{"identity", space}, {"people", static_cast<long long>(all.size())}, {"by_system", bs},
                       {"why", "recorded under another pseudonymisation key, or without one: these values can't be "
                               "matched with the others, so they are counted apart"}});
    }
    ojson wh = ojson::object();
    long long withheld_total = 0;
    for (const auto& [tool, n] : withheld) {
      wh[tool] = n;
      withheld_total += n;
    }
    long long seen_total = 0;
    for (const auto& [tool, n] : values_seen) seen_total += n;
    std::vector<std::string> keeping;
    for (const auto& [tool, n] : by_system.items()) keeping.push_back(tool);
    block["people"] = static_cast<long long>(kept_in.size());
    block["median"] = median;
    block["max"] = max;
    block["kept_in_more_than_one"] = several;
    block["people_by_systems"] = distribution;
    block["by_system"] = by_system;
    block["systems_keeping_people"] = keeping;
    block["overlap"] = overlap;
    block["identity"] = main.empty() ? ojson() : ojson(main);
    if (!harness_only.empty()) block["seen_only_in_harness_traffic"] = harness_only;
    block["not_linkable"] = other;
    block["withheld"] = {{"values", withheld_total}, {"by_system", wh},
                         {"note", "\"[personal]\" values (recorded without a pseudonymisation key) can't be told apart: "
                                  "the people behind them are unobservable, not absent"}};
    block["email_values"] = seen_total;
    block["evidence"] = {"observed"};
    block["rule"] = "a person is an email value (email-shaped, in a field whose name ends in email or emailAddress), "
                    "followed across systems by its pseudonymised token; a system keeps a person seen in one of its "
                    "successful responses, or sent to it in a successful write (a search's arguments don't count); "
                    "Optum's harness traffic counts, since what a system answers is what it holds";
    block["inputs"] = inputs_json(people_files);
    out["places_a_customer_is_kept"] = block;
    figures.push_back(figure("systems keeping customers", static_cast<long long>(keeping.size()), "systems", {"observed"},
                             "places_a_customer_is_kept", people_files));
    figures.push_back(figure("places a customer is kept (median)", median, "systems per person", {"observed"},
                             "places_a_customer_is_kept", people_files));
    figures.push_back(figure("places a customer is kept (max)", max, "systems per person", {"observed"},
                             "places_a_customer_is_kept", people_files));
    figures.push_back(figure("customers kept in more than one system", several, "people", {"observed"},
                             "places_a_customer_is_kept", people_files));
  }

  // -------------------------------------------------------------------------- lines of glue
  struct Comp {
    std::string id, trigger, runs_in;
    std::set<std::string> called, dependents, kinds;
    bool has_ops = false, inbound_static = false, inbound_observed = false, glue = false;
    std::string why;
  };
  std::map<std::string, Comp> comps;
  std::set<std::string> all_files;
  for (const auto& c : in.components) {
    Comp k;
    k.id = c.value("id", "");
    k.trigger = c.value("trigger", "");
    for (const auto& d : c.value("dependents", ojson::array())) k.dependents.insert(d.get<std::string>());
    k.kinds.insert("static");
    for (const auto& o : c.value("operations", ojson::array())) {
      k.has_ops = true;
      k.called.insert(o.value("system", ""));
      bool is_static = false;
      for (const auto& e : o.value("evidence", ojson::array())) is_static |= e == "static";
      if (!is_static) k.kinds.insert({"observed", "declared"});
    }
    for (const auto& [client, patterns] : dep.runs) {
      if (!dep.systems.count(client)) continue;  // runs in a declared system, not just a client
      for (const auto& p : patterns) {
        if (matches(p, k.id)) k.runs_in = client;
      }
    }
    k.inbound_static = k.trigger == "webhook";
    if (!k.runs_in.empty() && k.trigger.starts_with("not in the code")) {
      const auto t = tools.find(k.runs_in);
      k.inbound_observed = t != tools.end() && t->second.inbound > 0;
    }
    const auto fit = in.files.find(k.id);
    if (fit != in.files.end()) {
      for (const auto& f : fit->second) all_files.insert(f.string());
    }
    comps[k.id] = k;
  }
  bool used_observed = false;
  for (auto& [id, k] : comps) {
    const std::size_t n = k.called.size();
    if (n >= 2) {
      k.glue = true;
      k.why = "exchanges data with " + std::to_string(n) + " systems (" + join(sorted(k.called), ", ") + ")";
    } else if (n == 1 && (k.inbound_static || k.inbound_observed)) {
      k.glue = true;
      k.why = "calls " + *k.called.begin() + " with what it is sent: " +
              (k.inbound_static ? std::string("a webhook trigger in its flow")
                                : "requests recorded at " + k.runs_in + ", where the deployment runs it");
      if (k.inbound_observed && !k.inbound_static) {
        k.kinds.insert({"observed", "declared"});
        used_observed = true;
        if (tools.count(k.runs_in) && !tools[k.runs_in].file.empty()) all_files.insert(tools[k.runs_in].file);
      }
    }
    if (k.glue && k.kinds.count("observed")) used_observed = true;
  }
  {
    ojson glue = ojson::array(), shared = ojson::array(), flows = ojson::array(), not_glue = ojson::array();
    long long lines = 0, nodes = 0, comment_lines = 0, glue_components = 0;
    std::set<std::string> kinds = {"static"};
    auto lines_of = [&](const std::string& id, ojson& entry) {
      long long code = 0, comment = 0;
      ojson files = ojson::array();
      const auto fit = in.files.find(id);
      if (fit != in.files.end()) {
        for (const auto& f : fit->second) {
          const LineCount lc = count_lines(f);
          files.push_back({{"path", f.string()}, {"lines", lc.code}, {"language", lc.language}});
          code += lc.code;
          comment += lc.comment;
        }
      }
      entry["lines"] = code;
      entry["comment_lines"] = comment;
      entry["files"] = files;
      lines += code;
      comment_lines += comment;
    };
    for (const auto& [id, k] : comps) {
      if (!k.glue) {
        if (k.has_ops) not_glue.push_back({{"component", id}, {"why", "calls only " + join(sorted(k.called), ", ") + ", and nothing sends it data"}});
        continue;
      }
      kinds.insert(k.kinds.begin(), k.kinds.end());
      ++glue_components;
      ojson e = ojson::object();
      e["component"] = id;
      e["why"] = k.why;
      e["evidence"] = sorted(k.kinds);
      const auto sit = in.steps.find(id);
      if (sit != in.steps.end() && sit->second > 0) {
        e["nodes"] = sit->second;
        nodes += sit->second;
        flows.push_back(e);
      } else {
        lines_of(id, e);
        glue.push_back(e);
      }
    }
    for (const auto& [id, k] : comps) {
      if (k.has_ops || k.dependents.empty()) continue;
      std::vector<std::string> others;
      for (const auto& d : k.dependents) {
        const auto dit = comps.find(d);
        if (dit == comps.end() || !dit->second.glue) others.push_back(d);
      }
      ojson e = ojson::object();
      e["component"] = id;
      if (others.empty()) {
        e["why"] = "shared code used only by glue (" + join(sorted(k.dependents), ", ") + ")";
        lines_of(id, e);
        glue.push_back(e);
      } else {
        e["why"] = "shared code also used by components that aren't glue (" + join(others, ", ") + "): not counted";
        shared.push_back(e);
      }
    }
    if (used_observed) all_files.insert(dep_path);
    ojson block = ojson::object();
    block["value"] = lines;
    block["comment_lines"] = comment_lines;
    block["flow_nodes"] = nodes;
    block["components"] = glue;
    block["flows"] = flows;
    block["shared_code_not_counted"] = shared;
    block["not_glue"] = not_glue;
    block["evidence"] = sorted(kinds);
    block["rule"] = "a component is glue if it exchanges data with two or more systems: the systems it calls (from "
                    "its code or its recorded traffic), plus, when it calls one, data sent to it (a webhook trigger in "
                    "its code, or requests recorded at the system the deployment runs it in); its lines are the "
                    "non-blank, non-comment lines of its files; shared code counts when only glue uses it; automation "
                    "flows count their nodes instead, apart";
    block["inputs"] = inputs_json(all_files);
    out["lines_of_glue"] = block;
    figures.push_back(figure("lines of glue", lines, "lines", kinds, "lines_of_glue", all_files));
    figures.push_back(figure("glue automation flow nodes", nodes, "nodes", kinds, "lines_of_glue", all_files));
    figures.push_back(figure("glue components", glue_components, "components", kinds,
                             "lines_of_glue", all_files));
  }

  // ---------------------------------------------------------------------------- integrations
  {
    struct Pair {
      long long calls = 0;
      std::set<std::string> evidence;
    };
    std::map<std::pair<std::string, std::string>, Pair> pairs;  // (component, system)
    struct Path {
      std::set<std::string> via, via_observed;
      bool inbound = false;
    };
    std::map<std::pair<std::string, std::string>, Path> paths;  // (from, to)
    std::set<std::string> inputs = {dep_path};
    for (const auto& c : in.components) {
      const std::string id = c.value("id", "");
      std::map<std::string, bool> reads, writes;  // system -> observed
      for (const auto& o : c.value("operations", ojson::array())) {
        const std::string sys = o.value("system", "");
        bool recorded = false;
        for (const auto& e : o.value("evidence", ojson::array())) recorded |= e == "recorded";
        Pair& p = pairs[{id, sys}];
        p.calls += o.value("calls_seen", 0LL);
        p.evidence.insert(recorded ? "observed" : "static");
        const std::string access = o.value("access", "");
        if (access == "read") reads[sys] = reads[sys] || recorded;
        else if (access == "write") writes[sys] = writes[sys] || recorded;
      }
      const Comp& k = comps[id];
      for (const auto& [to, wobs] : writes) {
        for (const auto& [from, robs] : reads) {
          if (from == to) continue;
          Path& p = paths[{from, to}];
          p.via.insert(id);
          if (robs && wobs) p.via_observed.insert(id);
        }
        if ((k.inbound_static || k.inbound_observed) && k.runs_in != to && !k.runs_in.empty()) {
          Path& p = paths[{k.runs_in, to}];
          p.inbound = true;
          p.via.insert(id);
          if (k.inbound_observed && wobs) p.via_observed.insert(id);
        }
      }
    }
    ojson observed = ojson::array(), static_only = ojson::array();
    for (const auto& [key, p] : pairs) {
      ojson e = {{"component", key.first}, {"system", key.second}, {"calls", p.calls}};
      if (p.evidence.count("observed")) {
        observed.push_back(e);
        if (tools.count(key.second) && !tools[key.second].file.empty()) inputs.insert(tools[key.second].file);
        const auto fit = in.files.find(key.first);
        if (fit != in.files.end()) {
          for (const auto& f : fit->second) inputs.insert(f.string());
        }
      } else {
        static_only.push_back(e);
      }
    }
    ojson path_list = ojson::array();
    long long observed_paths = 0;
    for (const auto& [key, p] : paths) {
      ojson e = ojson::object();
      e["from"] = key.first;
      e["to"] = key.second;
      if (p.inbound) e["from_is"] = "data sent to " + key.first + ", where the component runs";
      e["via"] = sorted(p.via);
      e["observed"] = !p.via_observed.empty();
      if (!p.via_observed.empty()) ++observed_paths;
      path_list.push_back(e);
    }
    ojson block = ojson::object();
    block["value"] = static_cast<long long>(observed.size());
    block["pairs"] = observed;
    block["static_only"] = static_only;
    block["data_paths"] = {{"value", observed_paths}, {"paths", path_list}};
    block["evidence"] = {"declared", "observed", "static"};
    block["rule"] = "an integration is a (component, system) pair seen in the recorded traffic (attributed to the "
                    "component through the deployment's runs and its code's endpoints); pairs only the code shows are "
                    "listed apart; a data path is a system a component reads (or is sent data at) to a system it "
                    "writes, observed when both sides were seen in the traffic";
    block["inputs"] = inputs_json(inputs);
    out["integrations"] = block;
    if (have_recordings) {
      figures.push_back(figure("integrations", static_cast<long long>(observed.size()), "component-system pairs",
                               {"declared", "observed", "static"}, "integrations", inputs));
      figures.push_back(figure("system-to-system data paths", observed_paths, "paths", {"declared", "observed", "static"},
                               "integrations", inputs));
    }
  }

  out["figures"] = figures;
  return out;
}

std::string simplicity_markdown(const ojson& s) {
  std::ostringstream o;
  o << "\n## Simplicity\n\n";
  o << "| Figure | Value | Unit | Evidence |\n|---|---|---|---|\n";
  for (const auto& f : s["figures"]) {
    std::vector<std::string> ev;
    for (const auto& e : f["evidence"]) ev.push_back(e.get<std::string>());
    o << "| " << f["name"].get<std::string>() << " | " << number_text(f["value"]) << " | " << f["unit"].get<std::string>()
      << " | " << join(ev, ", ") << " |\n";
  }
  const auto& sp = s["services_paid_for"];
  std::vector<std::string> paid;
  for (const auto& p : sp["paid"]) paid.push_back(p["system"].get<std::string>());
  o << "\nPaid for: " << (paid.empty() ? "none declared" : join(paid, ", ")) << ".";
  if (!sp["paid_but_unused"].empty()) {
    std::vector<std::string> u;
    for (const auto& x : sp["paid_but_unused"]) u.push_back(x["system"].get<std::string>() + " (" + x["why"].get<std::string>() + ")");
    o << " Paid for but unused in the window: " << join(u, "; ") << ".";
  }
  if (!sp["retired"].empty()) {
    std::vector<std::string> r;
    for (const auto& x : sp["retired"]) {
      r.push_back(x["system"].get<std::string>() + " (since " + x["since"].get<std::string>() + ")" +
                  (x.contains("warning") ? " **" + x["warning"].get<std::string>() + "**" : ""));
    }
    o << " Retired: " << join(r, "; ") << ".";
  }
  if (!sp["used_but_not_declared"].empty()) {
    std::vector<std::string> nd;
    for (const auto& u : sp["used_but_not_declared"]) nd.push_back(u["system"].get<std::string>());
    o << " Called but not declared (paid for or not, the deployment doesn't say): " << join(nd, ", ") << ".";
  }
  o << "\n";
  if (s.contains("places_a_customer_is_kept")) {
    const auto& k = s["places_a_customer_is_kept"];
    std::vector<std::string> bs, dist;
    for (const auto& [sys, n] : k["by_system"].items()) bs.push_back(sys + " " + n.dump());
    for (const auto& [kk, n] : k["people_by_systems"].items()) dist.push_back(n.dump() + " in " + kk);
    const long long people = k["people"].get<long long>();
    const std::size_t systems = k["systems_keeping_people"].size();
    o << "\nCustomers, followed by their email token: " << people << (people == 1 ? " person" : " people") << " in "
      << systems << (systems == 1 ? " system" : " systems") << " (" << join(bs, ", ") << "); people by the number of "
      << "systems keeping them: " << join(dist, ", ") << ". Email values withheld (unobservable): "
      << k["withheld"]["values"].dump() << ".";
    for (const auto& x : k["not_linkable"]) {
      o << " Not linkable with these: " << x["people"].dump() << " recorded as " << x["identity"].get<std::string>() << ".";
    }
    o << "\n";
  }
  const auto& g = s["lines_of_glue"];
  std::vector<std::string> gl;
  for (const auto& c : g["components"]) gl.push_back("`" + c["component"].get<std::string>() + "` " + c["lines"].dump() + " lines");
  for (const auto& c : g["flows"]) gl.push_back("`" + c["component"].get<std::string>() + "` " + c["nodes"].dump() + " nodes");
  o << "\nGlue: " << (gl.empty() ? "none" : join(gl, ", ")) << ".\n";
  const auto& ig = s["integrations"];
  std::vector<std::string> paths;
  for (const auto& p : ig["data_paths"]["paths"]) {
    if (p["observed"].get<bool>()) paths.push_back(p["from"].get<std::string>() + " → " + p["to"].get<std::string>());
  }
  o << "\nData paths observed: " << (paths.empty() ? "none" : join(paths, ", ")) << ".\n";
  return o.str();
}

// ---------------------------------------------------------------------------------- compare

ojson compare_models(const ojson& before, const ojson& after) {
  ojson out = ojson::object();
  std::vector<std::string> problems, warnings;
  const ojson none;
  const ojson& sb = before.contains("simplicity") ? before["simplicity"] : none;
  const ojson& sa = after.contains("simplicity") ? after["simplicity"] : none;
  if (sb.is_null()) problems.push_back("the before model has no simplicity figures: make it again with this optum model");
  if (sa.is_null()) problems.push_back("the after model has no simplicity figures: make it again with this optum model");
  auto side = [](const ojson& m) {
    ojson j = ojson::object();
    j["source"] = m.value("source", "");
    j["window"] = m.value("window", ojson::array({nullptr, nullptr}));
    return j;
  };
  out["before"] = side(before);
  out["after"] = side(after);
  if (!sb.is_null() && !sa.is_null()) {
    if (sb.value("rules", "") != sa.value("rules", "")) {
      problems.push_back("made under different rules (" + sb.value("rules", "?") + " and " + sa.value("rules", "?") +
                         "): make both with the same optum");
    }
    const ojson wb = before.value("window", ojson()), wa = after.value("window", ojson());
    const bool hb = wb.is_array() && wb.size() == 2 && wb[0].is_string();
    const bool ha = wa.is_array() && wa.size() == 2 && wa[0].is_string();
    if (hb != ha) {
      problems.push_back(std::string("only the ") + (hb ? "before" : "after") +
                         " model read recordings: the observed figures (use, customers, integrations) have nothing to be set against");
    }
    if (hb && ha) {
      const auto b0 = parse_iso_time(wb[0].get<std::string>()), b1 = parse_iso_time(wb[1].get<std::string>());
      const auto a0 = parse_iso_time(wa[0].get<std::string>()), a1 = parse_iso_time(wa[1].get<std::string>());
      if (b0 && b1 && a0 && a1) {
        const double db = *b1 - *b0, da = *a1 - *a0;
        auto hours = [](double sec) {
          std::ostringstream s;
          s.precision(3);
          s << sec / 3600.0 << " h";
          return s.str();
        };
        if (wb == wa) {
          warnings.push_back("both models read the same recorded window (" + wb[0].get<std::string>() + " to " +
                             wb[1].get<std::string>() + "): the observed figures can only differ through the code or "
                             "the deployment, not through what happened");
        } else if (*a0 < *b1) {
          warnings.push_back("the windows overlap or are in the wrong order: before " + wb[0].get<std::string>() + " to " +
                             wb[1].get<std::string>() + ", after " + wa[0].get<std::string>() + " to " +
                             wa[1].get<std::string>());
        }
        if (db > 0 && da > 0 && std::max(db, da) / std::min(db, da) > 2.0) {
          warnings.push_back("the windows differ in length by more than 2 times (before " + hours(db) + ", after " +
                             hours(da) + "): use, customers seen and integrations depend on how long was watched");
        }
      }
    }
    std::set<std::string> sys_b, sys_a;
    for (const auto& n : sb.value("services_paid_for", ojson::object()).value("declared_systems", ojson::array())) sys_b.insert(n.get<std::string>());
    for (const auto& n : sa.value("services_paid_for", ojson::object()).value("declared_systems", ojson::array())) sys_a.insert(n.get<std::string>());
    std::vector<std::string> only_b, only_a;
    std::set_difference(sys_b.begin(), sys_b.end(), sys_a.begin(), sys_a.end(), std::back_inserter(only_b));
    std::set_difference(sys_a.begin(), sys_a.end(), sys_b.begin(), sys_b.end(), std::back_inserter(only_a));
    if (!only_b.empty() || !only_a.empty()) {
      warnings.push_back("the deployments declare different systems (before only: " + (only_b.empty() ? "none" : join(only_b, ", ")) +
                         "; after only: " + (only_a.empty() ? "none" : join(only_a, ", ")) +
                         "): a cancelled service should stay declared with \"retired\", so both count the same systems");
    }
    if (sb.contains("places_a_customer_is_kept") && sa.contains("places_a_customer_is_kept")) {
      const auto& kb = sb["places_a_customer_is_kept"];
      const auto& ka = sa["places_a_customer_is_kept"];
      auto withheld_of = [](const ojson& k) { return k.value("withheld", ojson::object()).value("values", 0.0); };
      auto share = [&](const ojson& k) {
        const double w = withheld_of(k), v = k.value("email_values", 0.0);
        return w + v > 0 ? w / (w + v) : 0.0;
      };
      const bool blind_b = kb.value("people", 0LL) == 0 && withheld_of(kb) > 0;
      const bool blind_a = ka.value("people", 0LL) == 0 && withheld_of(ka) > 0;
      if (blind_b != blind_a) {
        problems.push_back(std::string("the ") + (blind_b ? "before" : "after") +
                           " recordings withheld every email value (no pseudonymisation key): its customer figures "
                           "count nobody, not no one");
      }
      for (const auto& [name, k] : {std::pair<const char*, const ojson*>{"before", &kb}, {"after", &ka}}) {
        long long apart = 0;
        std::vector<std::string> spaces;
        for (const auto& x : k->value("not_linkable", ojson::array())) {
          apart += x.value("people", 0LL);
          spaces.push_back(x.value("identity", "?"));
        }
        if (apart) {
          warnings.push_back(std::string("the ") + name + " model leaves out " + std::to_string(apart) +
                             " people recorded under another identity (" + join(spaces, ", ") + ", followed by " +
                             k->value("identity", "?") + "): its customer figures are a lower bound");
        }
      }
      if (blind_b == blind_a && std::abs(share(kb) - share(ka)) > 0.10) {
        std::ostringstream s;
        s.precision(3);
        s << "email values withheld: " << share(kb) * 100 << "% before, " << share(ka) * 100
          << "% after: the customer figures see different shares of the people";
        warnings.push_back(s.str());
      }
    }
  }
  ojson figures = ojson::array();
  std::vector<std::string> names;
  std::map<std::string, std::pair<ojson, ojson>> by;
  for (const auto& [s, first] : {std::pair<const ojson*, bool>{&sb, true}, {&sa, false}}) {
    if (s->is_null() || !s->contains("figures")) continue;
    for (const auto& f : (*s)["figures"]) {
      const std::string n = f["name"].get<std::string>();
      if (!by.count(n)) names.push_back(n);
      (first ? by[n].first : by[n].second) = f;
    }
  }
  for (const auto& n : names) {
    const auto& [fb, fa] = by[n];
    ojson f = ojson::object();
    f["name"] = n;
    f["unit"] = !fb.is_null() ? fb["unit"] : fa["unit"];
    f["before"] = fb.is_null() ? ojson() : fb["value"];
    f["after"] = fa.is_null() ? ojson() : fa["value"];
    if (f["before"].is_number() && f["after"].is_number()) {
      const double d = f["after"].get<double>() - f["before"].get<double>();
      f["change"] = d == std::floor(d) ? ojson(static_cast<long long>(d)) : ojson(d);
    } else {
      f["change"] = nullptr;
    }
    std::set<std::string> ev;
    for (const auto* x : {&fb, &fa}) {
      if (!x->is_null()) {
        for (const auto& e : (*x)["evidence"]) ev.insert(e.get<std::string>());
      }
    }
    f["evidence"] = sorted(ev);
    figures.push_back(f);
  }
  out["comparable"] = problems.empty();
  out["problems"] = problems;
  out["warnings"] = warnings;
  out["figures"] = figures;
  return out;
}

std::string comparison_markdown(const ojson& c) {
  std::ostringstream o;
  o << "# Simplicity, before and after\n\n";
  auto win = [](const ojson& w) {
    return w.is_array() && w.size() == 2 && w[0].is_string() ? w[0].get<std::string>() + " to " + w[1].get<std::string>()
                                                              : std::string("no recordings");
  };
  o << "Before: " << c["before"]["source"].get<std::string>() << ", " << win(c["before"]["window"]) << ".  \n";
  o << "After: " << c["after"]["source"].get<std::string>() << ", " << win(c["after"]["window"]) << ".\n\n";
  for (const auto& p : c["problems"]) o << "**NOT COMPARABLE:** " << p.get<std::string>() << "\n\n";
  for (const auto& w : c["warnings"]) o << "**WARNING:** " << w.get<std::string>() << "\n\n";
  o << "| Figure | Before | After | Change | Evidence |\n|---|---|---|---|---|\n";
  for (const auto& f : c["figures"]) {
    std::string change = number_text(f["change"]);
    if (f["change"].is_number() && f["change"].get<double>() > 0) change = "+" + change;
    std::vector<std::string> ev;
    for (const auto& e : f["evidence"]) ev.push_back(e.get<std::string>());
    o << "| " << f["name"].get<std::string>() << " (" << f["unit"].get<std::string>() << ") | " << number_text(f["before"])
      << " | " << number_text(f["after"]) << " | " << change << " | " << join(ev, ", ") << " |\n";
  }
  return o.str();
}

}  // namespace optum
