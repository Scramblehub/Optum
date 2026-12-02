// optum provenance: where each part of a generated service comes from (provenance.hpp).
#include "optum/provenance.hpp"

#include <algorithm>
#include <fstream>
#include <map>
#include <random>
#include <regex>
#include <set>
#include <sstream>

#include "optum/audit.hpp"
#include "optum/generate.hpp"
#include "optum/ir.hpp"
#include "optum/store.hpp"

namespace optum {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using ojson = nlohmann::ordered_json;

// Text that may have come from a vendor rather than the customer's behaviour: markup, or prose (a
// dozen words or more, mostly letters). Code-like constants (a GraphQL document, a path) aren't.
bool looks_like_vendor_text(const std::string& s) {
  static const std::regex markup(R"(<\s*(p|div|span|br|b|i|a|h[1-6]|li|ul|table)\b[^>]*>)", std::regex::icase);
  if (std::regex_search(s, markup)) return true;
  if (s.find('{') != std::string::npos || s.find('(') != std::string::npos) return false;  // code-like
  std::istringstream ss(s);
  int words = 0;
  for (std::string w; ss >> w;) words += std::any_of(w.begin(), w.end(), [](char c) { return std::isalpha(static_cast<unsigned char>(c)); });
  return words >= 12;
}

void strings_in(const json& v, const std::string& at, std::vector<std::pair<std::string, std::string>>& out) {
  if (v.is_string()) out.emplace_back(at, v.get<std::string>());
  else if (v.is_object())
    for (const auto& [k, x] : v.items()) strings_in(x, at.empty() ? k : at + "." + k, out);
  else if (v.is_array())
    for (std::size_t i = 0; i < v.size(); ++i) strings_in(v[i], at + "[" + std::to_string(i) + "]", out);
}

}  // namespace

ojson provenance(const ProvenanceInputs& in) {
  const bool js = fs::exists(in.service / "service.js");
  const fs::path code_file = in.service / (js ? "service.js" : "service.py");
  if (!fs::exists(code_file) || !fs::exists(in.service / "plan.json")) throw IrError(in.service.string() + ": not a generated service (no service file or plan.json)");
  std::ifstream pf(in.service / "plan.json"), af(in.service / "answers.json"), cf(code_file);
  const ojson plan = ojson::parse(pf);
  const json answers = af ? json::parse(af, nullptr, false) : json();
  std::vector<std::string> lines;
  for (std::string l; std::getline(cf, l);) lines.push_back(l);

  // The header: the plan it was generated from and who approved it.
  static const std::regex header(R"(Plan: ([0-9a-f]{16}) .*approved by (.+) and (.+) \(audit: ([^)]+)\))");
  std::string plan_in_code, audit_subject;
  std::vector<std::string> approvers;
  bool test_bench = false;
  for (const auto& l : lines) {
    std::smatch m;
    if (std::regex_search(l, m, header)) plan_in_code = m[1], approvers = {m[2], m[3]}, audit_subject = m[4];
    if (l.find("TEST BENCH") != std::string::npos) test_bench = true;
  }
  const std::string hash = plan_hash(plan);
  ojson findings = ojson::array();
  if (plan_in_code != hash)
    findings.push_back({{"finding", "the code isn't the plan's"}, {"plan", hash}, {"code_says", plan_in_code},
                        {"so", "plan.json and the service differ: generate again from the approved plan"}});

  // Each step: its evidence and its line in the code.
  ojson steps = ojson::array();
  for (const auto& st : plan["steps"]) {
    const long n = st["n"].get<long>();
    const std::regex at(js ? "\\br" + std::to_string(n) + "\\b(\\.push\\(| = await)" : "\\br" + std::to_string(n) + "\\b( = |\\.append\\()");
    long line = 0;
    for (std::size_t i = 0; i < lines.size() && !line; ++i)
      if (std::regex_search(lines[i], at)) line = static_cast<long>(i + 1);
    ojson fields = ojson::array();
    for (const auto& f : st["fields"]) fields.push_back({{"path", f["path"]}, {"source", f["source"]}, {"support", f["support"]}});
    ojson s = {{"step", n}, {"label", st["label"]}, {"operation", st["operation"]}, {"system", st["system"]}, {"access", st["access"]},
               {"fields", fields}, {"code", line ? ojson(code_file.filename().string() + ":" + std::to_string(line)) : ojson(nullptr)}};
    for (const char* k : {"only_if", "for_each"})
      if (st.contains(k)) s[k] = st[k];
    if (!line) findings.push_back({{"finding", "a plan step not found in the code"}, {"step", n}});
    steps.push_back(s);
  }

  // The store entries copied in, with their origin and licence.
  static const std::regex from_store(R"(--- from the function store: (\w+) \()");
  std::set<std::string> names;
  for (const auto& l : lines) {
    std::smatch m;
    if (std::regex_search(l, m, from_store)) names.insert(m[1]);
  }
  std::map<std::string, ojson> known;
  for (const auto& st : in.stores)
    for (const auto& e : store_list(st))
      if (e.value("language", "python") == (js ? "js" : "python")) known.try_emplace(e["name"].get<std::string>(), e);
  std::set<std::string> allowed(in.allowed_licences.begin(), in.allowed_licences.end());
  ojson entries = ojson::array();
  for (const auto& n : names) {
    if (!known.count(n)) {
      entries.push_back({{"name", n}, {"origin", nullptr}, {"licence", nullptr}});
      findings.push_back({{"finding", "a store entry with no record"}, {"entry", n}, {"so", "its origin and licence aren't known: don't ship it"}});
      continue;
    }
    const auto& e = known[n];
    const std::string lic = e.value("licence", "");
    entries.push_back({{"name", n}, {"origin", e.value("origin", "")}, {"licence", lic}, {"sources", e.value("sources", ojson::array())},
                       {"evidence", e.value("evidence", ojson::array())}});
    const std::string l = lic;
    const bool own = l.find("Optum's own") != std::string::npos;
    const bool copyleft = l.find("GPL") != std::string::npos || l.find("AGPL") != std::string::npos;
    if (lic.empty() || (!own && !allowed.count(lic)))
      findings.push_back({{"finding", copyleft ? "a copyleft licence" : lic.empty() ? "no licence recorded" : "a licence not on the customer's list"},
                          {"entry", n}, {"licence", lic}, {"so", "counsel checks it against the customer's use, or allow it (--allow-licence)"}});
  }

  // The wall: free text in what crossed (the plan, the answers) that may be a vendor's.
  std::vector<std::pair<std::string, std::string>> texts;
  strings_in(json::parse(plan.dump()), "plan", texts);
  if (!answers.is_discarded()) strings_in(answers, "answers", texts);
  ojson wall = ojson::array();
  for (const auto& [where, s] : texts)
    if (where.find(".why") == std::string::npos && where.find("about") == std::string::npos && where.find(".support") == std::string::npos &&
        looks_like_vendor_text(s))
      wall.push_back({{"at", where}, {"text", s.size() > 120 ? s.substr(0, 117) + "..." : s}});
  for (const auto& w : wall)
    findings.push_back({{"finding", "free text crossed the wall?"}, {"at", w["at"]}, {"so", "check it's the customer's, not the vendor's (UI or help text): docs/plans/ip-clean-room.md"}});

  ojson out = ojson::object();
  out["service"] = in.service.string();
  out["language"] = js ? "js" : "python";
  out["target"] = plan.value("target", "");
  out["plan"] = hash;
  out["approval"] = {{"by", approvers}, {"audit", audit_subject}, {"test_bench", test_bench}};
  out["answers"] = answers.is_discarded() ? ojson(nullptr) : ojson(answers.value("service", ""));
  out["steps"] = steps;
  out["store_entries"] = entries;
  out["wall"] = wall;
  const fs::path polish = in.service / "polish.jsonl";
  std::set<std::string> polished_files;  // the files the polish log names, by their name in the service
  if (fs::exists(polish)) {
    std::ifstream p(polish);
    for (std::string l; std::getline(p, l);) {
      const json e = json::parse(l, nullptr, false);
      if (e.is_object() && e.contains("file") && e["file"].is_string()) polished_files.insert(e["file"].get<std::string>());
    }
  }
  auto polished = [&](const std::string& name) {
    for (const auto& f : polished_files)
      if (f == name || (f.size() > name.size() && f.compare(f.size() - name.size(), name.size(), name) == 0 && f[f.size() - name.size() - 1] == '/'))
        return true;
    return false;
  };

  // The code against what its approved plan generates: the same inputs, the same files.
  ojson regen;
  if (in.audit_log.empty()) {
    regen = {{"checked", false}, {"why", "no audit log given (--audit): the code was matched to the plan by its header and step markers only"}};
  } else if (const AuditCheck c = audit_verify(in.audit_log); !c.ok) {
    regen = {{"checked", false}, {"why", "the audit log is broken"}};
    findings.push_back({{"finding", "the audit log is broken"}, {"problem", c.problem}});
  } else if (answers.is_discarded() || !answers.is_object()) {
    regen = {{"checked", false}, {"why", "no answers.json: the service can't be generated again"}};
    findings.push_back({{"finding", "the code can't be checked against its plan"}, {"why", "no readable answers.json"}});
  } else {
    std::random_device rd;
    const fs::path tmp = fs::temp_directory_path() / ("optum-provenance-" + hash + "-" + std::to_string(rd()));
    GenerateInputs gi;
    gi.plan = plan;
    gi.answers = answers;
    gi.audit_log = in.audit_log;
    gi.stores = in.stores;
    gi.out = tmp;
    gi.test_bench = test_bench;
    gi.language = js ? "js" : "python";
    gi.approval_any_time = true;
    try {
      const ojson rep = generate_service(gi);
      ojson same = ojson::array(), changed_by_polish = ojson::array(), differs = ojson::array();
      for (const auto& f : rep["files"]) {
        const std::string name = f.get<std::string>();
        auto read = [](const fs::path& p) {
          std::ifstream x(p, std::ios::binary);
          return x ? std::string((std::istreambuf_iterator<char>(x)), std::istreambuf_iterator<char>()) : std::string("\x01missing");
        };
        if (read(tmp / name) == read(in.service / name)) same.push_back(name);
        else if (polished(name)) changed_by_polish.push_back(name);
        else {
          differs.push_back(name);
          findings.push_back({{"finding", "the code isn't what its approved plan generates"}, {"file", name},
                              {"so", "a change no polish session logged: review it, or generate again from the approved plan"}});
        }
      }
      std::vector<std::string> log_who = rep["approved_by"].get<std::vector<std::string>>(), code_who = approvers;
      std::sort(log_who.begin(), log_who.end());
      std::sort(code_who.begin(), code_who.end());
      if (log_who != code_who)
        findings.push_back({{"finding", "the code's approvers aren't the audit log's"}, {"code_says", approvers}, {"audit_log", rep["approved_by"]}});
      regen = {{"checked", true}, {"audit_log", in.audit_log.string()}, {"approved_by", rep["approved_by"]}, {"same", same},
               {"changed_by_polish", changed_by_polish}, {"differs", differs}};
    } catch (const std::exception& e) {
      regen = {{"checked", false}, {"why", e.what()}};
      findings.push_back({{"finding", "the plan can't be generated from the audit log's approvals"}, {"why", e.what()}});
    }
    std::error_code ec;
    fs::remove_all(tmp, ec);
  }
  out["regenerated"] = regen;

  ojson pol = ojson::array();
  if (fs::exists(polish)) {
    std::ifstream p(polish);
    for (std::string l; std::getline(p, l);) {
      json e = json::parse(l, nullptr, false);
      if (!e.is_discarded()) pol.push_back(ojson::parse(e.dump()));
    }
  }
  out["polish"] = fs::exists(polish) ? pol : ojson("no polish session recorded");
  out["findings"] = findings;
  return out;
}

std::string provenance_markdown(const ojson& r) {
  std::ostringstream s;
  s << "# Provenance: " << r["target"].get<std::string>() << "\n\n" << r["service"].get<std::string>() << " (" << r["language"].get<std::string>()
    << "), from plan " << r["plan"].get<std::string>() << ", approved by ";
  for (const auto& a : r["approval"]["by"]) s << a.get<std::string>() << " ";
  s << "(" << r["approval"]["audit"].get<std::string>() << ")" << (r["approval"]["test_bench"].get<bool>() ? ", on the test bench" : "") << ".\n\n## Steps\n\n";
  for (const auto& st : r["steps"]) {
    s << "- **" << st["step"].dump() << ". " << st["label"].get<std::string>() << "** (" << st["operation"].get<std::string>() << ", "
      << st["access"].get<std::string>() << ") at " << (st["code"].is_string() ? st["code"].get<std::string>() : "?") << "\n";
    for (const auto& f : st["fields"]) s << "  - `" << f["path"].get<std::string>() << "` from " << f["source"].dump() << " (" << f["support"].get<std::string>() << ")\n";
  }
  s << "\n## From the function store\n\n";
  for (const auto& e : r["store_entries"])
    s << "- " << e["name"].get<std::string>() << ": " << (e["origin"].is_string() ? e["origin"].get<std::string>() : "?") << ", licence "
      << (e["licence"].is_string() ? e["licence"].get<std::string>() : "?") << "\n";
  const auto& rg = r["regenerated"];
  s << "\nRegenerated from the approved plan: "
    << (rg["checked"].get<bool>() ? std::to_string(rg["same"].size()) + " files the same, " + std::to_string(rg["changed_by_polish"].size()) +
                                        " changed by polish (logged), " + std::to_string(rg["differs"].size()) + " differing"
                                  : "not checked (" + rg["why"].get<std::string>() + ")")
    << ".\n";
  s << "\nPolish: " << (r["polish"].is_string() ? r["polish"].get<std::string>() : std::to_string(r["polish"].size()) + " changes") << ".\n";
  if (!r["findings"].empty()) {
    s << "\n## Findings\n\n";
    for (const auto& f : r["findings"]) s << "- " << f["finding"].get<std::string>() << ": " << f.dump() << "\n";
  }
  return s.str();
}

}  // namespace optum
