#include "optum/replay.hpp"

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unistd.h>

#include "optum/ir.hpp"
#include "optum/process.hpp"

namespace optum {

extern const std::string_view kReplayRunner;

namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

bool is_read(const json& c) {
  const std::string op = c.value("op", "");
  if (op.starts_with("rpc ")) {
    const std::string m = op.substr(op.rfind('.') + 1);
    return m.starts_with("search") || m == "read" || m == "fields_get" || m == "name_search";
  }
  return op.starts_with("GET ");
}

// Equal as data (numbers compared as numbers); otherwise the first path where they differ.
std::string first_difference(const json& a, const json& b, const std::string& at = "") {
  if (a.is_number() && b.is_number()) return std::fabs(a.get<double>() - b.get<double>()) < 1e-9 ? "" : (at.empty() ? "." : at);
  if (a.type() != b.type()) return at.empty() ? "." : at;
  if (a.is_object()) {
    for (const auto& [k, v] : a.items()) {
      if (!b.contains(k)) return at + "." + k + " (only the candidate has it)";
      const std::string d = first_difference(v, b[k], at + "." + k);
      if (!d.empty()) return d;
    }
    for (const auto& [k, v] : b.items()) {
      (void)v;
      if (!a.contains(k)) return at + "." + k + " (only the old component has it)";
    }
    return "";
  }
  if (a.is_array()) {
    if (a.size() != b.size()) return at + " (" + std::to_string(a.size()) + " items against " + std::to_string(b.size()) + ")";
    for (std::size_t i = 0; i < a.size(); ++i) {
      const std::string d = first_difference(a[i], b[i], at + "[" + std::to_string(i) + "]");
      if (!d.empty()) return d;
    }
    return "";
  }
  return a == b ? "" : (at.empty() ? "." : at);
}

}  // namespace

ojson replay_prepare(const PlanInputs& in) { return plan_cases(in); }

void replay_follow_plan(PlanInputs& in, const ojson& plan) {
  const std::string pcase = plan.value("case", "");
  if (pcase.empty()) throw IrError("replay prepare --plan: the plan names no case kind");
  if (!in.case_kind.empty() && in.case_kind != pcase)
    throw IrError("replay prepare: --case " + in.case_kind + " but the plan's cases are " + pcase + "; a replay must check the plan's unit of work");
  in.case_kind = pcase;
  // The plan's target: one component, several (replaces), or a capability.
  const std::string ptarget = plan.value("target", "");
  std::string pcap;
  std::vector<std::string> ptargets;
  if (ptarget.starts_with("capability:")) pcap = ptarget.substr(11);
  else if (plan.contains("replaces")) ptargets = plan["replaces"].get<std::vector<std::string>>();
  else if (!ptarget.empty()) ptargets = {ptarget};
  std::vector<std::string> given = in.targets;
  if (!in.target.empty()) given.push_back(in.target);
  if (given.empty() && in.capability.empty()) {
    in.targets = ptargets;
    in.capability = pcap;
    return;
  }
  std::sort(given.begin(), given.end());
  given.erase(std::unique(given.begin(), given.end()), given.end());
  std::sort(ptargets.begin(), ptargets.end());
  if (in.capability != pcap || (pcap.empty() && given != ptargets))
    throw IrError("replay prepare: the target given isn't the plan's (" + ptarget + ")");
}

json replay_run(const std::filesystem::path& service, const std::filesystem::path& mirror, const std::string& python) {
  // The runner's answer goes in a folder of this call's own: made by mkdtemp (owner-only, a new name every
  // time, so neither another user's planted file nor a second replay in this process can be in the way),
  // and removed however the call ends.
  std::string tmpl = (std::filesystem::temp_directory_path() / "optum-replay-XXXXXX").string();
  if (!::mkdtemp(tmpl.data())) throw IrError("replay: no private temporary folder (" + std::string(std::strerror(errno)) + ")");
  struct Cleanup {
    std::filesystem::path dir;
    ~Cleanup() {
      std::error_code ec;
      std::filesystem::remove_all(dir, ec);
    }
  } cleanup{tmpl};
  const auto out = cleanup.dir / "calls.json";
  const auto r = run_process({python, "-I", "-c", std::string(kReplayRunner), service.string(), mirror.string(), out.string()}, "",
                             std::chrono::milliseconds(600000));
  if (r.exit_code != 0) throw IrError("replay: the runner failed: " + r.err.substr(0, 600));
  std::ifstream in(out);
  if (!in) throw IrError("replay: the runner wrote no answer");
  try {
    return json::parse(in);
  } catch (const json::exception& e) {
    throw IrError(std::string("replay: the runner's answer isn't JSON (") + e.what() + ")");
  }
}

ojson replay_compare(const ojson& mirror, const json& calls) {
  ojson cases = ojson::array();
  long long equivalent = 0, differs = 0, not_covered = 0;
  for (const auto& c : mirror["cases"]) {
    const std::string id = c["id"].get<std::string>();
    ojson v = ojson::object();
    v["case"] = id;
    if (!calls.contains(id)) {
      v["verdict"] = "not covered";
      v["why"] = "not replayed";
      ++not_covered;
      cases.push_back(v);
      continue;
    }
    const json& got = calls[id];
    if (got.contains("not_covered")) {
      v["verdict"] = "not covered";
      v["why"] = "the recordings can't answer a read: " + got["not_covered"].get<std::string>();
      ++not_covered;
      cases.push_back(v);
      continue;
    }
    json old_w = json::array(), new_w = json::array();
    for (const auto& oc : c["old_calls"]) {
      const json j = json::parse(oc.dump());
      if (!is_read(j)) old_w.push_back(j);
    }
    for (const auto& nc : got["calls"]) {
      if (nc.value("access", "") == "write") new_w.push_back(nc);
    }
    std::string why;
    if (got.contains("error")) {
      why = "the candidate failed: " + got["error"].get<std::string>();
    } else {
      for (std::size_t i = 0; i < std::max(old_w.size(), new_w.size()) && why.empty(); ++i) {
        if (i >= new_w.size()) why = "write " + std::to_string(i + 1) + " (" + old_w[i]["label"].get<std::string>() + ") the candidate didn't make";
        else if (i >= old_w.size()) why = "write " + std::to_string(i + 1) + " (" + new_w[i]["op"].get<std::string>() + ") the old component didn't make";
        else {
          const std::string oop = old_w[i]["op"].get<std::string>(), nop = new_w[i]["op"].get<std::string>();
          const bool same_op = oop == nop || (!old_w[i].value("rpc", false) && nop.starts_with(oop.substr(0, oop.find(' '))) &&
                                              nop.substr(nop.find(' ') + 1) == old_w[i].value("path", ""));
          if (!same_op) why = "write " + std::to_string(i + 1) + ": the candidate did " + nop + ", the old component " + oop;
          else {
            // An RPC call's trailing empty keyword arguments ({}) are the same call as none at all.
            auto norm = [](json vals) {
              if (vals.is_array() && !vals.empty() && vals.back().is_object() && vals.back().empty()) vals.erase(vals.size() - 1);
              return vals;
            };
            const bool rpc = old_w[i].value("rpc", false);
            const std::string d = rpc ? first_difference(norm(new_w[i]["values"]), norm(old_w[i]["values"]))
                                      : first_difference(new_w[i]["values"], old_w[i]["values"]);
            if (!d.empty()) why = "write " + std::to_string(i + 1) + " (" + nop + ") differs at " + d;
          }
        }
      }
    }
    v["writes"] = static_cast<long long>(new_w.size());
    if (why.empty()) {
      v["verdict"] = "equivalent";
      ++equivalent;
    } else {
      v["verdict"] = "differs";
      v["why"] = why;
      ++differs;
    }
    cases.push_back(v);
  }
  const long long total = static_cast<long long>(cases.size());
  ojson report = ojson::object();
  report["target"] = mirror["target"];
  report["case"] = mirror["case"];
  report["summary"] = {{"cases", total}, {"equivalent", equivalent}, {"differs", differs}, {"not_covered", not_covered},
                       {"coverage", total ? std::round(1000.0 * static_cast<double>(total - not_covered) / static_cast<double>(total)) / 10.0 : 0.0}};
  report["meaning"] = "equivalent: the candidate made the old component's writes, in order, with the same values, from the same "
                      "starting state and event; it says nothing about cases not covered, or inputs never recorded";
  report["cases"] = cases;
  return report;
}

std::string replay_markdown(const ojson& r) {
  std::ostringstream s;
  const auto& m = r["summary"];
  s << "# Replay: a candidate for `" << r["target"].get<std::string>() << "`\n\n"
    << m["cases"].dump() << " recorded " << r["case"].get<std::string>() << ": **" << m["equivalent"].dump() << " equivalent**, "
    << m["differs"].dump() << " differ, " << m["not_covered"].dump() << " not covered (coverage " << m["coverage"].dump() << "%).\n\n"
    << r["meaning"].get<std::string>() << ".\n";
  bool header = false;
  for (const auto& c : r["cases"]) {
    if (c["verdict"] == "equivalent") continue;
    if (!header) s << "\n| Case | Verdict | Why |\n|---|---|---|\n", header = true;
    s << "| " << c["case"].get<std::string>() << " | " << c["verdict"].get<std::string>() << " | " << c.value("why", "") << " |\n";
  }
  return s.str();
}

}  // namespace optum
