// optum class-request: a change asked for, classed with its evidence (class_request.hpp).
#include "optum/class_request.hpp"

#include <algorithm>
#include <cctype>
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

const std::set<std::string>& common_words() {
  static const std::set<std::string> w = {
      "the", "and", "for", "with", "that", "this", "from", "into", "when", "then", "than", "them", "they", "their", "our", "your", "have",
      "has", "had", "can", "could", "would", "should", "will", "want", "wants", "like", "make", "made", "also", "each", "every", "any",
      "all", "some", "new", "add", "added", "change", "changed", "please", "need", "needs", "able", "get", "set", "use", "used", "show",
      "see", "way", "out", "not", "but", "are", "was", "were", "been", "being", "its", "it's", "who", "what", "which", "where", "how",
      "per", "via", "after", "before", "about", "there", "here", "more", "less", "only", "one", "two", "too", "very", "just", "status"};
  return w;
}

std::string singular(std::string w) {
  if (w.size() > 4 && w.ends_with("ies")) return w.substr(0, w.size() - 3) + "y";
  if (w.size() > 3 && w.ends_with("ses")) return w.substr(0, w.size() - 2);
  if (w.size() > 3 && w.back() == 's' && w[w.size() - 2] != 's') return w.substr(0, w.size() - 1);
  return w;
}

// Words of three letters or more, lower-cased and singular; identifiers split (partner_id, invoiceLines).
std::set<std::string> words(const std::string& text) {
  std::set<std::string> out;
  std::string cur;
  auto flush = [&] {
    if (cur.size() >= 3) {
      const std::string w = singular(cur);
      if (!common_words().count(w) && !common_words().count(cur)) out.insert(w);
    }
    cur.clear();
  };
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (std::isalpha(static_cast<unsigned char>(c))) {
      if (std::isupper(static_cast<unsigned char>(c)) && !cur.empty() && std::islower(static_cast<unsigned char>(cur.back()))) flush();
      cur += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    } else {
      flush();
    }
  }
  flush();
  return out;
}

struct Step {
  std::string where, what;  // the workflow or service; the step as shown
  std::set<std::string> words;
};

}  // namespace

ojson class_request(const ClassRequestInputs& in) {
  const auto asked = words(in.request);
  if (asked.empty()) throw IrError("class-request: the request has no words to match (say what should change)");
  std::vector<Step> steps;
  std::vector<std::string> searched;
  json kinds = in.model.value("case_kinds", json::array());
  if (kinds.empty() && in.model.contains("workflows") && in.model["workflows"].contains("case")) kinds.push_back(in.model["workflows"]);
  for (const auto& k : kinds) {
    const std::string wf = k.value("case", "");
    searched.push_back("workflow: " + wf);
    std::set<std::string> seen;
    for (const auto& v : k.value("variants", json::array()))
      for (const auto& st : v.value("steps", json::array()))
        if (st.is_string() && seen.insert(st.get<std::string>()).second) {
          auto w = words(st.get<std::string>());
          for (const auto& x : words(wf)) w.insert(x);
          steps.push_back({"workflow " + wf, st.get<std::string>(), w});
        }
  }
  for (const auto& dir : in.services) {
    std::ifstream f(dir / "plan.json");
    if (!f) throw IrError((dir / "plan.json").string() + ": cannot open");
    const json plan = json::parse(f);
    const std::string where = "plan " + plan.value("target", dir.string());
    searched.push_back(where);
    for (const auto& st : plan.value("steps", json::array())) {
      std::string what = std::to_string(st.value("n", 0)) + ". " + st.value("label", "") + " (" + st.value("operation", "") + ")";
      auto w = words(st.value("label", "") + " " + st.value("operation", "") + " " + st.value("system", ""));
      for (const auto& fl : st.value("fields", json::array())) {
        const std::string path = fl.value("path", "");
        for (const auto& x : words(path)) w.insert(x);
      }
      for (const auto& x : words(plan.value("case", ""))) w.insert(x);
      steps.push_back({where, what, w});
    }
  }
  if (steps.empty()) throw IrError("class-request: no workflow and no plan to search (give a model with workflows, or --service)");

  struct Hit {
    const Step* step;
    std::vector<std::string> common;
  };
  std::vector<Hit> hits;
  for (const auto& st : steps) {
    Hit h{&st, {}};
    for (const auto& w : asked)
      if (st.words.count(w)) h.common.push_back(w);
    if (!h.common.empty()) hits.push_back(h);
  }
  std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.common.size() > b.common.size(); });
  const std::size_t best = hits.empty() ? 0 : hits.front().common.size();
  std::string cls, why;
  if (best >= 2) {
    cls = "polish or preference change";
    why = "it touches an existing step: the change is to that step (a field, an order, a rule), not a new capability";
  } else if (best == 1) {
    cls = "unclear";
    why = "one word in common with a recorded step: a person decides, with the closest steps shown";
  } else {
    cls = "feature service";
    why = "nothing the recordings show does anything like it: built by people as an attached service, priced apart, kept out of the like-for-like numbers";
  }
  ojson closest = ojson::array();
  for (std::size_t i = 0; i < hits.size() && i < 5; ++i)
    if (hits[i].common.size() == best || best >= 2)
      closest.push_back({{"in", hits[i].step->where}, {"step", hits[i].step->what}, {"words_in_common", hits[i].common}});
  ojson out = ojson::object();
  out["request"] = in.request;
  out["class"] = cls;
  out["why"] = why;
  out["words"] = std::vector<std::string>(asked.begin(), asked.end());
  out["closest"] = closest;
  out["searched"] = searched;
  out["steps_searched"] = steps.size();
  out["rule"] = "two words or more in common with a step: a change to it; one: unclear, a person decides; none: a feature service";
  return out;
}

std::string class_request_markdown(const ojson& r) {
  std::ostringstream s;
  s << "# A request, classed\n\n> " << r["request"].get<std::string>() << "\n\n**" << r["class"].get<std::string>() << "**: "
    << r["why"].get<std::string>() << ".\n";
  if (!r["closest"].empty()) {
    s << "\n## Closest steps\n\n";
    for (const auto& c : r["closest"]) {
      std::string w;
      for (const auto& x : c["words_in_common"]) w += (w.empty() ? "" : ", ") + x.get<std::string>();
      s << "- " << c["in"].get<std::string>() << ": " << c["step"].get<std::string>() << " (" << w << ")\n";
    }
  }
  s << "\n## Searched (" << r["steps_searched"].dump() << " steps)\n\n";
  for (const auto& x : r["searched"]) s << "- " << x.get<std::string>() << "\n";
  return s.str();
}

}  // namespace optum
