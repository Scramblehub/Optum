#include "optum/store.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>

#include "optum/audit.hpp"
#include "optum/infer.hpp"
#include "optum/process.hpp"

namespace optum {
namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;
namespace fs = std::filesystem;

// Runs one function on example inputs, in a fresh Python with nothing but its own code and imports.
constexpr const char* kRunner = R"PY(
import json, sys
req = json.load(sys.stdin)
ns = {}
try:
    exec(compile(req["code"], "<store>", "exec"), ns)
    fn = ns[req["function"]]
except Exception as e:
    print(json.dumps({"load_error": f"{type(e).__name__}: {e}"}))
    sys.exit(0)
out = []
for args in req["cases"]:
    try:
        v = fn(*args)
        try:
            json.dumps(v)
            out.append({"value": v})
        except TypeError:
            out.append({"repr": repr(v)})
    except Exception as e:
        out.append({"error": type(e).__name__})
print(json.dumps({"results": out}))
)PY";

std::vector<std::string> read_lines(const fs::path& p) {
  std::ifstream in(p);
  std::vector<std::string> out;
  for (std::string l; std::getline(in, l);) out.push_back(l);
  return out;
}

std::size_t indent_of(const std::string& l) { return l.find_first_not_of(" \t") == std::string::npos ? std::string::npos : l.find_first_not_of(" \t"); }

// A Python function's text: from its def line, and every following line that is blank or indented
// deeper (its body), up to the next line at its own level.
std::string function_text(const std::vector<std::string>& lines, std::size_t def_index) {
  if (def_index >= lines.size()) return "";
  const std::size_t base = indent_of(lines[def_index]);
  std::string out = lines[def_index] + "\n";
  std::size_t last = def_index;
  for (std::size_t i = def_index + 1; i < lines.size(); ++i) {
    const std::size_t ind = indent_of(lines[i]);
    if (ind == std::string::npos) continue;
    if (ind <= base) break;
    last = i;
  }
  for (std::size_t i = def_index + 1; i <= last; ++i) out += lines[i] + "\n";
  return out;
}

std::size_t find_def(const std::vector<std::string>& lines, const std::string& name) {
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const auto& l = lines[i];
    const auto at = l.find("def " + name + "(");
    if (at != std::string::npos && l.find_first_not_of(" \t") == at) return i;
  }
  return std::string::npos;
}

bool word_in(const std::string& text, const std::string& w) {
  for (std::size_t at = text.find(w); at != std::string::npos; at = text.find(w, at + 1)) {
    const bool left = at == 0 || !(std::isalnum(static_cast<unsigned char>(text[at - 1])) || text[at - 1] == '_');
    const std::size_t end = at + w.size();
    const bool right = end >= text.size() || !(std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '_');
    if (left && right) return true;
  }
  return false;
}

// The module's top-level imports that the function uses (a name it binds appears in the function).
// An import of the company's own code (a module in the analysed tree) is returned in `project`.
std::string used_imports(const std::vector<std::string>& lines, const std::string& text, const fs::path& root,
                         std::vector<std::string>& project) {
  std::string out;
  for (const auto& l : lines) {
    if (!(l.starts_with("import ") || l.starts_with("from "))) continue;
    std::string module;
    std::vector<std::string> names;
    std::string body = l.substr(0, l.find('#'));
    if (body.starts_with("from ")) {
      const auto imp = body.find(" import ");
      if (imp == std::string::npos) continue;
      module = body.substr(5, imp - 5);
      std::stringstream ss(body.substr(imp + 8));
      for (std::string part; std::getline(ss, part, ',');) {
        const auto as = part.find(" as ");
        std::string n = as == std::string::npos ? part : part.substr(as + 4);
        n.erase(0, n.find_first_not_of(" ()"));
        n.erase(n.find_last_not_of(" ()") + 1);
        if (!n.empty()) names.push_back(n);
      }
    } else {
      std::stringstream ss(body.substr(7));
      for (std::string part; std::getline(ss, part, ',');) {
        const auto as = part.find(" as ");
        std::string n = as == std::string::npos ? part : part.substr(as + 4);
        n.erase(0, n.find_first_not_of(' '));
        n.erase(n.find_last_not_of(' ') + 1);
        if (module.empty()) module = n;
        names.push_back(n.substr(0, n.find('.')));
      }
    }
    module.erase(0, module.find_first_not_of(' '));
    module.erase(module.find_last_not_of(' ') + 1);
    bool used = false;
    for (const auto& n : names) used = used || word_in(text, n);
    if (!used) continue;
    const std::string top = module.substr(0, module.find('.'));
    if (top.starts_with(".") || fs::exists(root / (top + ".py")) || fs::is_directory(root / top)) project.push_back(module);
    else out += l + "\n";
  }
  return out;
}

// Parameter names of "def name(a, b=1, *args, c: int = 2):".
std::vector<std::string> params_of(const std::string& text) {
  const auto open = text.find('('), close = text.find("):");
  std::vector<std::string> out;
  if (open == std::string::npos || close == std::string::npos) return out;
  std::string cur;
  int depth = 0;
  auto flush = [&] {
    std::string p = cur.substr(0, cur.find_first_of(":="));
    p.erase(0, p.find_first_not_of(" \t\n*"));
    p.erase(p.find_last_not_of(" \t\n") + 1);
    if (!p.empty() && p != "self" && p != "cls" && p != "/") out.push_back(p);
    cur.clear();
  };
  for (std::size_t i = open + 1; i < close; ++i) {
    const char c = text[i];
    if (c == '(' || c == '[' || c == '{') ++depth;
    if (c == ')' || c == ']' || c == '}') --depth;
    if (c == ',' && depth == 0) flush();
    else cur += c;
  }
  flush();
  return out;
}

// What makes a function not copyable as it is: it talks to the outside or keeps state.
std::string impure_reason(const std::string& text) {
  static const std::vector<std::pair<std::string, std::string>> io = {
      {"open(", "opens files"}, {"requests.", "calls over HTTP"}, {"urllib", "calls over HTTP"},
      {"subprocess", "runs processes"}, {"socket", "uses the network"}, {"os.environ", "reads the environment"},
      {"print(", "prints"}, {"global ", "changes global state"}, {"input(", "reads input"}, {"time.sleep", "waits"}};
  for (const auto& [needle, why] : io) {
    if (text.find(needle) != std::string::npos) return why;
  }
  return "";
}

std::string collapse(const std::string& s) {
  std::string out;
  bool space = false;
  for (char c : s) {
    if (std::isspace(static_cast<unsigned char>(c))) space = true;
    else {
      if (space && !out.empty()) out += ' ';
      out += c;
      space = false;
    }
  }
  return out;
}

json run_cases(const std::string& python, const std::string& code, const std::string& name, const json& cases) {
  const json req = {{"code", code}, {"function", name}, {"cases", cases}};
  const auto r = run_process({python, "-I", "-c", kRunner}, req.dump(), std::chrono::milliseconds(20000));
  if (r.timed_out) return {{"load_error", "timed out"}};
  try {
    return json::parse(r.out);
  } catch (const json::exception&) {
    return {{"load_error", "no result (" + r.err.substr(0, 200) + ")"}};
  }
}

std::string now_utc() {
  const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

// Example values per field name, from pseudonymised records only (never personal data in the clear).
std::map<std::string, std::vector<json>> example_values(const fs::path& recordings) {
  std::map<std::string, std::vector<json>> out;
  if (recordings.empty() || !fs::is_directory(recordings)) return out;
  InferOptions io;
  io.recordings = recordings;
  std::function<void(const json&, const std::string&)> walk = [&](const json& v, const std::string& key) {
    if (v.is_object()) {
      for (const auto& [k, x] : v.items()) walk(x, k);
    } else if (v.is_array()) {
      for (const auto& x : v) walk(x, key);
    } else if (v.is_string() && !key.empty()) {
      std::string k;
      for (char c : key) k += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      auto& vals = out[k];
      if (vals.size() < 5 && std::find(vals.begin(), vals.end(), v) == vals.end()) vals.push_back(v);
    }
  };
  for (const auto& [tool, recs] : load_recordings(io)) {
    (void)tool;
    for (const auto& r : recs) {
      if (!r.value("personal", "").starts_with("pseudonymised")) continue;
      walk(r["request"]["body"], "");
      walk(r["response"]["body"], "");
    }
  }
  return out;
}

json make_cases(const std::vector<std::string>& params, const std::map<std::string, std::vector<json>>& examples) {
  const std::vector<json> edge = {json(nullptr), json(""), json("  Mixed   Case  ")};
  std::vector<std::vector<json>> pools;
  for (const auto& p : params) {
    std::vector<json> pool;
    for (const auto& [k, vals] : examples) {
      if (k == p || k.ends_with("_" + p) || p.ends_with("_" + k)) pool.insert(pool.end(), vals.begin(), vals.end());
    }
    if (pool.size() > 5) pool.resize(5);
    // Variations of real examples (upper case, padded): pseudonymised values arrive already tidy,
    // so these are what exercise a function's tidying.
    for (std::size_t i = 0, n = pool.size(); i < n && i < 2; ++i) {
      if (!pool[i].is_string()) continue;
      std::string v = pool[i].get<std::string>();
      for (auto& c : v) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      pool.push_back("  " + v + "  ");
    }
    pool.insert(pool.end(), edge.begin(), edge.end());
    pools.push_back(pool);
  }
  json cases = json::array();
  std::size_t rows = 0;
  for (const auto& pool : pools) rows = std::max(rows, pool.size());
  for (std::size_t r = 0; r < rows && cases.size() < 12; ++r) {
    json row = json::array();
    for (const auto& pool : pools) row.push_back(pool[r % pool.size()]);
    if (std::find(cases.begin(), cases.end(), row) == cases.end()) cases.push_back(row);
  }
  return cases;
}

}  // namespace

ojson store_harvest(const HarvestInputs& in) {
  if (!in.graph || !in.diagnosis) throw IrError("store harvest: needs a graph and its diagnosis");
  const auto examples = example_values(in.recordings);
  ojson added = ojson::array(), skipped = ojson::array();
  for (const auto& f : in.diagnosis->findings) {
    if (f.kind != "duplicated_logic") continue;
    const auto& members = f.evidence["members"];
    if (members.empty() || !members[0]["id"].get<std::string>().starts_with("py:")) {
      skipped.push_back({{"function", f.title}, {"reason", "only Python is harvested so far"}});
      continue;
    }
    struct Copy {
      std::string id, file, text, imports;
      std::size_t line = 0;
    };
    std::vector<Copy> copies;
    std::string name, needs_project;
    for (const auto& mm : members) {
      const std::string id = mm["id"].get<std::string>();
      const std::string fn = id.substr(id.find_last_of('.') + 1);
      const auto lines = read_lines(in.source_root / mm["file"].get<std::string>());
      const std::size_t at = find_def(lines, fn);
      if (at == std::string::npos) continue;
      name = fn;
      const std::string text = function_text(lines, at);
      std::vector<std::string> project;
      const std::string imports = used_imports(lines, text, in.source_root, project);
      if (!project.empty()) needs_project = "it uses the company's module " + project[0];
      copies.push_back({id, mm["file"].get<std::string>(), text, imports, at + 1});
    }
    if (copies.empty()) continue;
    if (!needs_project.empty()) {
      skipped.push_back({{"function", name}, {"reason", needs_project + " (copyable once that module's pieces are in the store)"}});
      continue;
    }
    const std::string why = impure_reason(copies[0].text);
    if (!why.empty()) {
      skipped.push_back({{"function", name}, {"reason", "not pure: it " + why}});
      continue;
    }
    // Calls into other project code make it depend on that code: not copyable alone (yet).
    bool calls_project = false;
    for (const auto& e : in.graph->edges()) {
      const std::string& from = in.graph->node(e.from).id;
      if (from == copies[0].id && e.kind != EdgeKind::Defines) calls_project = true;
    }
    if (calls_project) {
      skipped.push_back({{"function", name}, {"reason", "it calls other project code or reaches a system"}});
      continue;
    }
    const json cases = make_cases(params_of(copies[0].text), examples);
    // Every copy on the same inputs: they collapse into one entry only if they agree.
    json first;
    bool agree = true, loads = true;
    std::string problem;
    for (const auto& c : copies) {
      const json r = run_cases(in.python, c.imports + "\n" + c.text, name, cases);
      if (r.contains("load_error")) {
        loads = false;
        problem = r["load_error"].get<std::string>();
        break;
      }
      if (first.is_null()) first = r["results"];
      else if (r["results"] != first) agree = false;
    }
    if (!loads) {
      skipped.push_back({{"function", name}, {"reason", "it needs more than its own code and imports (" + problem + ")"}});
      continue;
    }
    if (!agree) {
      skipped.push_back({{"function", name}, {"reason", "its copies give different outputs on the same inputs"}});
      continue;
    }
    // The entry.
    const fs::path dir = in.store / "python" / name;
    fs::create_directories(dir);
    {
      std::ofstream code(dir / "code.py");
      code << "# " << name << ": harvested by optum store from the company's code (in-house). Copy, don't edit:\n"
           << "# the cases in cases.json pin its behaviour; entry.json says where it came from.\n"
           << copies[0].imports << "\n\n" << copies[0].text;
    }
    json cases_out = json::array();
    for (std::size_t i = 0; i < cases.size(); ++i) cases_out.push_back({{"args", cases[i]}, {"result", first[i]}});
    std::ofstream(dir / "cases.json") << cases_out.dump(1) << "\n";
    ojson sources = ojson::array();
    std::set<std::string> used_by;
    for (const auto& c : copies) {
      sources.push_back({{"file", c.file}, {"line", c.line}, {"function", c.id}, {"sha256", sha256_hex(c.text)}});
      for (const auto& e : in.graph->edges()) {
        if (e.kind == EdgeKind::Calls && in.graph->node(e.to).id == c.id) used_by.insert(in.graph->node(e.from).id);
      }
    }
    ojson entry = ojson::object();
    entry["name"] = name;
    entry["language"] = "python";
    entry["signature"] = copies[0].text.substr(0, copies[0].text.find('\n'));
    entry["origin"] = "in-house:company";
    entry["licence"] = "the company's own code";
    entry["fingerprint"] = sha256_hex(collapse(copies[0].text)).substr(0, 16);
    entry["sources"] = sources;
    entry["evidence"] = {f.title + " (diagnose, " + f.evidence.value("clone_type", "") + " copies)",
                         "all " + std::to_string(copies.size()) + " copies give the same outputs on " +
                             std::to_string(cases.size()) + " inputs (example values from pseudonymised recordings, and edge cases)",
                         "pure: no calls to other systems, files, the environment or other project code"};
    entry["used_by"] = std::vector<std::string>(used_by.begin(), used_by.end());
    entry["cases"] = cases.size();
    entry["harvested_at"] = now_utc();
    std::ofstream(dir / "entry.json") << entry.dump(1) << "\n";
    added.push_back({{"function", name}, {"copies", copies.size()}, {"cases", cases.size()}, {"path", dir.string()}});
  }
  ojson out = ojson::object();
  out["added"] = added;
  out["skipped"] = skipped;
  return out;
}

ojson store_list(const fs::path& store) {
  std::vector<ojson> entries;
  if (fs::is_directory(store)) {
    for (const auto& e : fs::recursive_directory_iterator(store)) {
      if (e.path().filename() != "entry.json") continue;
      std::ifstream in(e.path());
      ojson j = ojson::parse(in);
      j["path"] = e.path().parent_path().string();
      entries.push_back(j);
    }
  }
  // In-house first (the company's own, then Optum's), then third-party; by name within each.
  auto rank = [](const ojson& j) {
    const std::string o = j.value("origin", "");
    return o == "in-house:company" ? 0 : o.starts_with("in-house") ? 1 : 2;
  };
  std::stable_sort(entries.begin(), entries.end(), [&](const ojson& a, const ojson& b) {
    return rank(a) != rank(b) ? rank(a) < rank(b) : a.value("name", "") < b.value("name", "");
  });
  ojson out = ojson::array();
  for (auto& e : entries) out.push_back(e);
  return out;
}

ojson store_verify(const fs::path& store, const fs::path& code_root, const std::string& python) {
  ojson results = ojson::array();
  bool ok = true;
  for (const auto& e : store_list(store)) {
    const fs::path dir = e["path"].get<std::string>();
    std::ifstream code_in(dir / "code.py"), cases_in(dir / "cases.json");
    std::stringstream code;
    code << code_in.rdbuf();
    const json cases = json::parse(cases_in);
    json args = json::array(), want = json::array();
    for (const auto& c : cases) args.push_back(c["args"]), want.push_back(c["result"]);
    const json got = run_cases(python, code.str(), e["name"].get<std::string>(), args);
    std::size_t pass = 0;
    if (got.contains("results")) {
      for (std::size_t i = 0; i < want.size() && i < got["results"].size(); ++i) pass += got["results"][i] == want[i] ? 1 : 0;
    }
    ojson stale = ojson::array();
    if (!code_root.empty()) {
      for (const auto& s : e["sources"]) {
        const auto lines = read_lines(code_root / s["file"].get<std::string>());
        const std::string fn = s["function"].get<std::string>().substr(s["function"].get<std::string>().find_last_of('.') + 1);
        const std::size_t at = find_def(lines, fn);
        if (at == std::string::npos) stale.push_back(s["file"].get<std::string>() + ": " + fn + " is gone");
        else if (sha256_hex(function_text(lines, at)) != s["sha256"].get<std::string>()) {
          stale.push_back(s["file"].get<std::string>() + ": " + fn + " has changed since it was harvested");
        }
      }
    }
    const bool entry_ok = pass == want.size() && stale.empty();
    ok = ok && entry_ok;
    ojson r = ojson::object();
    r["name"] = e["name"];
    r["origin"] = e["origin"];
    r["cases_ok"] = pass;
    r["cases"] = want.size();
    r["stale_sources"] = stale;
    r["ok"] = entry_ok;
    results.push_back(r);
  }
  ojson out = ojson::object();
  out["entries"] = results;
  out["ok"] = ok;
  return out;
}

}  // namespace optum
