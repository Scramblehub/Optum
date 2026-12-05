#include "optum/person.hpp"

#include <optional>

#include <algorithm>
#include <cctype>
#include <map>
#include <random>
#include <set>
#include <sstream>

#include "optum/audit.hpp"
#include "optum/ir.hpp"

namespace optum {
namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

std::string id_text(const json& v) { return v.is_string() ? v.get<std::string>() : v.dump(); }
std::string ref(const std::string& tool, const json& id) { return tool + "\x1f" + id_text(id); }

std::string str(const json& j, const char* k) {
  return j.is_object() && j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : std::string();
}

// The request's identity, normalised exactly as the sources' keys are.
std::set<std::pair<std::string, std::string>> request_keys(const PersonInputs& in) {
  if (in.email.empty() && in.phone.empty()) throw IrError("person: give the request's identity (--email, --phone, or both)");
  json rec = {{"id", "request"}};
  if (!in.email.empty()) rec["email"] = in.email;
  if (!in.phone.empty()) rec["phone"] = in.phone;
  LinkOptions o = in.link;
  o.keys.clear();
  const ojson k = identity_keys({LinkSource{"the request", json{{"tool", "the request"}, {"records", json::array({rec})}}}}, o);
  std::set<std::pair<std::string, std::string>> out;
  for (const auto& key : k[0]["keys"]) out.insert({key["kind"].get<std::string>(), key["value"].get<std::string>()});
  if (!in.email.empty() && !std::any_of(out.begin(), out.end(), [](const auto& p) { return p.first == "email"; }))
    throw IrError("person: --email " + in.email + " isn't an email address");
  if (!in.phone.empty() && !std::any_of(out.begin(), out.end(), [](const auto& p) { return p.first == "phone"; }))
    throw IrError("person: --phone needs its country code (+44 ...), or --phone-country");
  return out;
}

struct Found {
  std::string tool;
  json id;
  std::string how;                  // why it's the person's
  bool ask = false;
  std::vector<std::string> identity_fields;  // the fields holding the request's identity
};

// The values the rules write in place of someone's data ("erased@erased.invalid", "Erased person"):
// on an anonymised record they're nobody's identity.
std::set<std::string> placeholders(const json& rules) {
  std::set<std::string> out;
  if (rules.is_object() && rules.contains("sources") && rules["sources"].is_object())
    for (const auto& [tool, r] : rules["sources"].items())
      if (r.contains("set") && r["set"].is_object())
        for (const auto& [k, v] : r["set"].items())
          if (v.is_string()) {
            std::string low = v.get<std::string>();
            for (auto& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            out.insert(low);
          }
  return out;
}

// Every record's identity keys, less the rules' placeholders.
ojson keys_of(const PersonInputs& in) {
  ojson recs = identity_keys(in.sources, in.link);
  const auto ph = placeholders(in.rules);
  if (ph.empty()) return recs;
  for (auto& r : recs) {
    ojson kept = ojson::array();
    for (const auto& k : r["keys"])
      if (!ph.count(k["value"].get<std::string>())) kept.push_back(k);
    r["keys"] = kept;
  }
  return recs;
}

// Every record that's the person's, and those to ask about.
std::vector<Found> find_person(const PersonInputs& in, const std::set<std::pair<std::string, std::string>>& wanted) {
  const ojson recs = keys_of(in);
  std::vector<Found> out;
  std::map<std::string, std::size_t> index;  // ref -> out position
  std::set<std::string> ids;                 // declared-id keys the person's records carry
  for (const auto& r : recs) {
    std::vector<std::string> how, fields;
    bool only_shared = true;  // matched only through a shared mailbox
    for (const auto& k : r["keys"]) {
      if (wanted.count({k["kind"].get<std::string>(), k["value"].get<std::string>()})) {
        how.push_back(k["kind"].get<std::string>() + " in " + k["field"].get<std::string>());
        fields.push_back(k["field"].get<std::string>());
        if (!(k["kind"] == "email" && shared_mailbox(k["value"].get<std::string>()))) only_shared = false;
      }
    }
    if (how.empty()) continue;
    if (only_shared) {  // info@, sales@: several people use it, so this record may be anyone's
      index[ref(r["tool"].get<std::string>(), r["id"])] = out.size();
      out.push_back({r["tool"].get<std::string>(), r["id"],
                     "holds the requested email, a shared mailbox (a role address several people use): theirs, or a colleague's?", true, fields});
      continue;
    }
    std::string h;
    for (const auto& x : how) h += (h.empty() ? "holds the requested " : ", ") + x;
    // It holds one requested key, but another email (or phone) than the request gave and not the
    // requested one: a shared phone, a shared inbox? A person decides; it's never erased on that alone.
    std::set<std::string> kinds_wanted, kinds_matched;
    for (const auto& [kind, v] : wanted) kinds_wanted.insert(kind);
    std::string other;
    for (const auto& k : r["keys"])
      if (wanted.count({k["kind"].get<std::string>(), k["value"].get<std::string>()})) kinds_matched.insert(k["kind"].get<std::string>());
    for (const auto& k : r["keys"]) {
      const std::string kind = k["kind"].get<std::string>();
      if (kinds_wanted.count(kind) && !kinds_matched.count(kind)) other = kind + " (" + k["field"].get<std::string>() + ")";
    }
    index[ref(r["tool"].get<std::string>(), r["id"])] = out.size();
    if (!other.empty()) {
      out.push_back({r["tool"].get<std::string>(), r["id"],
                     h + ", but another " + other + " than the request's: shared with someone else, or theirs?", true, fields});
      continue;  // its other keys aren't theirs either: nothing follows from it
    }
    out.push_back({r["tool"].get<std::string>(), r["id"], h, false, fields});
    for (const auto& k : r["keys"])
      if (k["kind"] == "id") ids.insert(k["value"].get<std::string>());
  }
  // Records joined to theirs by a declared id (an invoice's partner), to a fixed point.
  for (bool grew = true; grew;) {
    grew = false;
    for (const auto& r : recs) {
      const std::string rr = ref(r["tool"].get<std::string>(), r["id"]);
      if (index.count(rr)) continue;
      for (const auto& k : r["keys"]) {
        if (k["kind"] != "id" || !ids.count(k["value"].get<std::string>())) continue;
        index[rr] = out.size();
        out.push_back({r["tool"].get<std::string>(), r["id"], "points at one of theirs: " + k["value"].get<std::string>() + " in " +
                                                               k["field"].get<std::string>() + " (a declared id)",
                       false, {}});
        for (const auto& k2 : r["keys"])
          if (k2["kind"] == "id") ids.insert(k2["value"].get<std::string>());
        grew = true;
        break;
      }
    }
  }
  // Another email or phone their records hold, on a record that doesn't hold the requested one: maybe
  // theirs, maybe someone sharing it. Asked, never assumed.
  std::set<std::pair<std::string, std::string>> theirs;
  for (const auto& r : recs)
    if (index.count(ref(r["tool"].get<std::string>(), r["id"])))
      for (const auto& k : r["keys"])
        if (k["kind"] != "id") theirs.insert({k["kind"].get<std::string>(), k["value"].get<std::string>()});
  for (const auto& r : recs) {
    const std::string rr = ref(r["tool"].get<std::string>(), r["id"]);
    if (index.count(rr)) continue;
    for (const auto& k : r["keys"]) {
      if (k["kind"] == "id" || !theirs.count({k["kind"].get<std::string>(), k["value"].get<std::string>()})) continue;
      index[rr] = out.size();
      out.push_back({r["tool"].get<std::string>(), r["id"],
                     "shares a " + k["kind"].get<std::string>() + " (" + k["field"].get<std::string>() +
                         ") with one of their records, but not the requested identity: theirs, or someone sharing it?",
                     true, {}});
      break;
    }
  }
  return out;
}

const json* at_path(const json& rec, const std::string& path) {
  const json* v = &rec;
  std::size_t at = 0;
  while (at <= path.size()) {
    const std::size_t dot = std::min(path.find('.', at), path.size());
    const std::string part = path.substr(at, dot - at);
    if (!v->is_object() || !v->contains(part)) return nullptr;
    v = &(*v)[part];
    at = dot + 1;
  }
  return v;
}

bool empty_value(const json* v) {
  return !v || v->is_null() || (v->is_string() && v->get<std::string>().empty()) || (v->is_boolean() && !v->get<bool>());
}

// A record's fields as declared paths: "billing.email" for billing.email, "phones[0].number" stays
// as found (rules name the dotted path without positions).
std::string without_positions(const std::string& f) {
  std::string out;
  for (std::size_t i = 0; i < f.size(); ++i) {
    if (f[i] == '[') {
      i = f.find(']', i);
      if (i == std::string::npos) break;
      continue;
    }
    out += f[i];
  }
  return out;
}

// An id that is itself personal data (a table keyed by email, a phone): the plan, which outlives
// the erasure, carries a random token for it instead. Anything derived from it (a hash) would still
// name the person to whoever knows the email.
bool personal_id(const json& id) {
  if (!id.is_string()) return false;
  const std::string s = id.get<std::string>();
  if (s.find('@') != std::string::npos) return true;
  std::size_t digits = 0;
  for (char c : s) digits += std::isdigit(static_cast<unsigned char>(c)) ? 1 : 0;
  return digits >= 7 && s.find_first_not_of("+0123456789 -().") == std::string::npos;
}

std::string token() {
  static std::random_device rd;
  std::ostringstream t;
  t << "personal-id-" << std::hex << rd() << rd();
  return t.str();
}

const json& rule_for(const json& rules, const std::string& tool) {
  static const json none;
  if (!rules.is_object() || !rules.contains("sources") || !rules["sources"].is_object()) return none;
  return rules["sources"].contains(tool) ? rules["sources"][tool] : none;
}

void check_rules(const json& rules) {
  if (!rules.is_object() || !rules.contains("sources") || !rules["sources"].is_object())
    throw IrError("person: the rules need \"sources\": {\"<tool>\": {\"action\": \"delete\"|\"anonymise\"|\"keep\", ...}}");
  for (const auto& [tool, r] : rules["sources"].items()) {
    const std::string a = str(r, "action");
    if (a != "delete" && a != "anonymise" && a != "keep")
      throw IrError("person: rules for " + tool + ": action must be delete, anonymise or keep, got \"" + a + "\"");
    if (a == "delete" && r.value("regulated", false))
      throw IrError("person: rules for " + tool + ": a regulated source is never deleted (keep it, or anonymise what the law allows)");
    const bool fields = r.contains("fields") && r["fields"].is_array() && !r["fields"].empty();
    const bool sets = r.contains("set") && r["set"].is_object() && !r["set"].empty();
    if (a == "anonymise" && !fields && !sets)
      throw IrError("person: rules for " + tool + ": anonymise needs the fields to empty (\"fields\") or to overwrite (\"set\")");
    if (r.contains("set") && !r["set"].is_object())
      throw IrError("person: rules for " + tool + ": \"set\" is {field: the value that replaces theirs}");
  }
}

// Each source record by the name the linker gives it (link.cpp): its id; "#<n>" for a record without
// one; and "<id>#<n>" for a later record repeating an id already seen in the tool, n its position. The
// same rule here, so a duplicate's export is its own row, never the last one with that id.
std::map<std::string, const json*> records_by_ref(const std::vector<LinkSource>& sources) {
  std::map<std::string, const json*> out;
  for (const auto& s : sources) {
    if (!s.data.contains("records")) continue;
    const std::string tool = s.data["tool"].get<std::string>();
    std::set<std::string> seen;
    std::size_t n = 0;
    for (const auto& r : s.data["records"]) {
      ++n;
      std::string name = r.contains("id") ? id_text(r["id"]) : std::string();
      if (name.empty() || name == "null") name = "#" + std::to_string(n);
      if (!seen.insert(name).second) name += "#" + std::to_string(n);
      out[ref(tool, json(name))] = &r;
      if (r.contains("id") && name == id_text(r["id"])) out[ref(tool, r["id"])] = &r;  // a numeric id by its own value too
    }
  }
  return out;
}

// How many records in each tool carry each raw id ("" for none): a duplicated id can't name one row.
std::map<std::string, std::map<std::string, long long>> id_counts(const std::vector<LinkSource>& sources) {
  std::map<std::string, std::map<std::string, long long>> out;
  for (const auto& s : sources) {
    if (!s.data.contains("records")) continue;
    auto& c = out[s.data["tool"].get<std::string>()];
    for (const auto& r : s.data["records"]) {
      const std::string t = r.contains("id") ? id_text(r["id"]) : std::string();
      ++c[t == "null" ? std::string() : t];
    }
  }
  return out;
}

// "<base>#<digits>": the base, if the name has that shape.
std::optional<std::string> positional_base(const std::string& name) {
  const auto h = name.rfind('#');
  if (h == std::string::npos || h + 1 >= name.size()) return std::nullopt;
  for (std::size_t i = h + 1; i < name.size(); ++i)
    if (!std::isdigit(static_cast<unsigned char>(name[i]))) return std::nullopt;
  return name.substr(0, h);
}

}  // namespace

PersonResult build_person_request(const PersonInputs& in) {
  check_rules(in.rules);
  const auto wanted = request_keys(in);
  const auto found = find_person(in, wanted);
  const auto by_ref = records_by_ref(in.sources);
  const auto counts = id_counts(in.sources);

  ojson records = ojson::array(), warnings = ojson::array(), exported = ojson::array(), asked = ojson::array();
  ojson not_theirs = ojson::array(), ids = ojson::object();
  std::map<std::string, long long> by_action;
  auto plan_id_of = [&](const json& id) -> ojson {
    if (!personal_id(id)) return ojson(id);
    const std::string t = token();
    ids[t] = ojson(id);
    return t;
  };
  for (auto f : found) {
    if (const auto d = in.decided.find(f.tool + ":" + id_text(f.id)); d != in.decided.end() && f.ask) {
      if (!d->second) {
        not_theirs.push_back({{"tool", f.tool}, {"id", plan_id_of(f.id)}, {"found", f.how}});
        continue;
      }
      f.ask = false;
      f.how += "; a person decided it's theirs";
    }
    ojson r = {{"tool", f.tool}, {"id", plan_id_of(f.id)}, {"found", f.how}};
    {
      // Its id is shared with another row in the tool (or it has none): rows can't be told apart by id,
      // so verifying it later is by hand (the rows' positions move as rows are deleted).
      const std::string name = id_text(f.id);
      const auto base = positional_base(name);
      const auto& c = counts.count(f.tool) ? counts.at(f.tool) : std::map<std::string, long long>{};
      auto count_of = [&](const std::string& k) { return c.count(k) ? c.at(k) : 0LL; };
      if (count_of(name) > 1 || (base && count_of(*base) >= 1 && count_of(name) == 0)) r["duplicate_id"] = true;
    }
    const json& rule = rule_for(in.rules, f.tool);
    if (f.ask) {
      r["action"] = "ask";
      r["why"] = "a person decides whether it's theirs before anything is done to it";
      asked.push_back({{"tool", f.tool}, {"id", r["id"]}});
    } else if (rule.is_null()) {
      r["action"] = "ask";
      r["why"] = "no rule for " + f.tool + ": add one (delete, anonymise or keep) to the rules";
    } else {
      const std::string a = str(rule, "action");
      r["action"] = a;
      r["why"] = str(rule, "why").empty() ? "the rules for " + f.tool : str(rule, "why");
      if (a == "anonymise") {
        r["fields"] = rule.contains("fields") ? rule["fields"] : json::array();
        std::set<std::string> emptied;
        for (const auto& x : r["fields"]) emptied.insert(x.get<std::string>());
        if (rule.contains("set")) {
          r["set"] = rule["set"];  // the values that replace theirs ("Erased person"): not personal data
          for (const auto& [k, v] : rule["set"].items()) emptied.insert(k);
        }
        for (const auto& idf : f.identity_fields)
          if (!emptied.count(without_positions(idf)))
            warnings.push_back(f.tool + " " + id_text(r["id"]) + ": anonymising leaves " + idf +
                               ", which holds the requested identity: add it to the rule's fields");
      }
      if (a == "keep" && rule.contains("keep_for")) r["keep_for"] = rule["keep_for"];
      if (rule.value("regulated", false)) r["regulated"] = true;
    }
    ++by_action[r["action"].get<std::string>()];
    records.push_back(r);
    if (!f.ask) {
      const auto it = by_ref.find(ref(f.tool, f.id));
      exported.push_back({{"tool", f.tool}, {"id", f.id}, {"plan_id", r["id"]}, {"record", it == by_ref.end() ? ojson(nullptr) : ojson(*it->second)}});
    }
  }
  ojson sources = ojson::array();
  for (const auto& s : in.sources) sources.push_back(s.data["tool"].get<std::string>());
  ojson plan = {{"person_version", "0.1"},
                {"rules",
                 "the person's records: every record holding the requested identity (duplicates in one tool included), and "
                 "every record pointing at one of theirs through a declared id. A record sharing only another key with theirs "
                 "is 'ask'. Each record's action is the customer's rule for its source; a source without one is 'ask'; a "
                 "regulated source is never deleted. No values here, and not the identity either (even a hash of an "
                 "email names it to anyone who knows the email): the export holds them, for the person."},
                {"sources", sources},
                {"records", records},
                {"summary", {{"records", records.size()}, {"by_action", by_action}}},
                {"decided_not_theirs", not_theirs},
                {"warnings", warnings}};
  plan["plan_id"] = sha256_hex(ojson({{"records", records}, {"decided_not_theirs", not_theirs}}).dump()).substr(0, 16);
  ojson ids_out = {{"person_ids_version", "0.1"}, {"plan_id", plan["plan_id"]}, {"ids", ids},
                   {"why", "the plan's tokens for ids that are personal data: needed to carry the plan out and check it; "
                           "delete this file once the check passes, and the plan names no one"}};
  ojson ex = {{"person_export_version", "0.1"},
              {"identity", {{"email", in.email.empty() ? ojson(nullptr) : ojson(in.email)}, {"phone", in.phone.empty() ? ojson(nullptr) : ojson(in.phone)}}},
              {"plan_id", plan["plan_id"]},
              {"records", exported},
              {"not_included", {{"records", asked}, {"why", "records that may be someone else's: included once a person decides they're theirs"}}}};
  return {plan, ex, ids_out};
}

ojson verify_person_request(const ojson& plan_in, const PersonInputs& in, const ojson& ids) {
  // The plan's tokens back to the ids they stand for.
  ojson plan = plan_in;
  const ojson& map = ids.contains("ids") ? ids["ids"] : ids;
  auto untoken = [&](ojson& rec) {
    if (rec["id"].is_string() && rec["id"].get<std::string>().rfind("personal-id-", 0) == 0) {
      if (!map.contains(rec["id"].get<std::string>()))
        throw IrError("person: the plan's " + rec["id"].get<std::string>() + " isn't in the ids file (give --ids)");
      rec["id"] = map[rec["id"].get<std::string>()];
    }
  };
  for (auto& r : plan["records"]) untoken(r);
  if (plan.contains("decided_not_theirs"))
    for (auto& r : plan["decided_not_theirs"]) untoken(r);
  const auto wanted = request_keys(in);
  const auto by_ref = records_by_ref(in.sources);
  const auto counts = id_counts(in.sources);
  std::set<std::string> tools;
  for (const auto& s : in.sources) tools.insert(s.data["tool"].get<std::string>());
  ojson checks = ojson::array();
  long long failed = 0, undecided = 0;
  std::set<std::string> planned, kept, failed_refs;
  for (std::size_t i = 0; i < plan["records"].size(); ++i) {
    const auto& r = plan["records"][i];
    const std::string tool = r["tool"].get<std::string>(), action = r["action"].get<std::string>();
    const std::string rr = ref(tool, r["id"]);
    planned.insert(rr);
    ojson c = {{"tool", tool}, {"id", plan_in["records"][i]["id"]}, {"action", action}};  // the plan's own id: its token, if personal
    const auto it = by_ref.find(rr);
    const bool present = it != by_ref.end();
    std::string result, detail;
    // An id that names more than one row, then or now, can't say which row is which: "ok" only when no row
    // with it is left (a deletion done); anything else is checked by hand, never assumed.
    const std::string name = id_text(r["id"]);
    const auto base = positional_base(name);
    const auto& tc = counts.count(tool) ? counts.at(tool) : std::map<std::string, long long>{};
    auto count_of = [&](const std::string& k) { return tc.count(k) ? tc.at(k) : 0LL; };
    const long long same_id = count_of(name) + (base ? count_of(*base) : 0);
    const bool ambiguous = r.value("duplicate_id", false) || count_of(name) > 1 || (base && count_of(*base) >= 1 && count_of(name) == 0);
    if (!tools.count(tool)) {
      result = "not checked";
      detail = "no export of " + tool + " given";
    } else if (action != "ask" && ambiguous && !(action == "delete" && same_id == 0)) {
      result = "failed";
      detail = "its id is shared with other rows in " + tool + ", so they can't be told apart by id: check this record by hand";
    } else if (action == "delete" && ambiguous && same_id == 0) {
      result = "ok";
      detail = "gone: no row with its id is left";
    } else if (action == "ask") {
      result = "undecided";
      detail = "a person has yet to decide";
      ++undecided;
    } else if (action == "delete") {
      result = present ? "failed" : "ok";
      detail = present ? "still there" : "gone";
    } else if (action == "keep") {
      kept.insert(rr);
      result = present ? "ok" : "failed";
      detail = present ? "kept, as the law requires" : "gone, though it was to be kept";
    } else {  // anonymise
      kept.insert(rr);
      if (!present) {
        result = "failed";
        detail = "gone, though it was to be anonymised and kept";
      } else {
        std::vector<std::string> left;
        for (const auto& f : r["fields"])
          if (!empty_value(at_path(*it->second, f.get<std::string>()))) left.push_back(f.get<std::string>());
        if (r.contains("set"))
          for (const auto& [f, want] : r["set"].items()) {
            const json* v = at_path(*it->second, f);
            if (!v || *v != json::parse(want.dump())) left.push_back(f);
          }
        result = left.empty() ? "ok" : "failed";
        detail = "fields emptied";
        if (!left.empty()) {
          detail = "not emptied:";
          for (const auto& l : left) detail += " " + l;
        }
      }
    }
    if (result == "failed") {
      ++failed;
      failed_refs.insert(rr);
    }
    c["result"] = result;
    c["detail"] = detail;
    checks.push_back(c);
  }
  // Nothing may hold the identity now, except records kept as they are (the law's).
  ojson still = ojson::array();
  for (const auto& r : keys_of(in)) {
    const std::string rr = ref(r["tool"].get<std::string>(), r["id"]);
    bool holds = false;
    for (const auto& k : r["keys"]) holds = holds || wanted.count({k["kind"].get<std::string>(), k["value"].get<std::string>()});
    if (!holds) continue;
    bool kept_as_is = false;
    for (const auto& p : plan["records"])
      if (ref(p["tool"].get<std::string>(), p["id"]) == rr && p["action"] == "keep") kept_as_is = true;
    bool not_theirs = false;
    for (const auto& d : plan.contains("decided_not_theirs") ? plan["decided_not_theirs"] : ojson::array())
      if (ref(d["tool"].get<std::string>(), d["id"]) == rr) not_theirs = true;
    if (kept_as_is || not_theirs || failed_refs.count(rr)) continue;  // kept by law, someone else's, or already failed
    still.push_back({{"tool", r["tool"]}, {"id", personal_id(r["id"]) ? ojson("(an id that is personal data)") : ojson(r["id"])},
                     {"why", planned.count(rr) ? "still holds the requested identity after its action" : "holds the requested identity, and isn't in the plan (new since, or missed)"}});
    ++failed;
  }
  return {{"person_verify_version", "0.1"},
          {"plan_id", plan["plan_id"]},
          {"ok", failed == 0 && undecided == 0},
          {"failed", failed},
          {"undecided", undecided},
          {"checks", checks},
          {"still_holding_the_identity", still}};
}

std::string person_plan_markdown(const ojson& p) {
  std::ostringstream md;
  md << "# Personal data request: plan " << p["plan_id"].get<std::string>() << "\n\n" << p["rules"].get<std::string>() << "\n\n";
  md << p["summary"]["records"] << " records:";
  for (const auto& [a, n] : p["summary"]["by_action"].items()) md << " " << n << " " << a << ";";
  md << "\n\n| Source | Record | Action | Why | Found |\n|---|---|---|---|---|\n";
  for (const auto& r : p["records"]) {
    std::string action = r["action"].get<std::string>();
    if (r.contains("fields")) {
      action += " (";
      for (std::size_t i = 0; i < r["fields"].size(); ++i) action += (i ? ", " : "") + r["fields"][i].get<std::string>();
      action += ")";
    }
    if (r.contains("set")) {
      action += " (overwritten:";
      for (const auto& [k, v] : r["set"].items()) action += " " + k;
      action += ")";
    }
    if (r.contains("keep_for")) action += ", for " + r["keep_for"].get<std::string>();
    md << "| " << r["tool"].get<std::string>() << " | " << id_text(r["id"]) << " | " << action << " | " << r["why"].get<std::string>()
       << " | " << r["found"].get<std::string>() << " |\n";
  }
  if (!p["decided_not_theirs"].empty()) {
    md << "\n## Decided not theirs\n\n";
    for (const auto& r : p["decided_not_theirs"])
      md << "- " << r["tool"].get<std::string>() << " " << id_text(r["id"]) << ": " << r["found"].get<std::string>() << "\n";
  }
  if (!p["warnings"].empty()) {
    md << "\n## Warnings\n\n";
    for (const auto& w : p["warnings"]) md << "- " << w.get<std::string>() << "\n";
  }
  return md.str();
}

std::string person_verify_markdown(const ojson& c) {
  std::ostringstream md;
  md << "# Personal data request: check of plan " << c["plan_id"].get<std::string>() << "\n\n"
     << (c["ok"].get<bool>() ? "**Done:** every action checked." : "**Not done:** " + c["failed"].dump() + " failed, " + c["undecided"].dump() + " undecided.")
     << "\n\n| Source | Record | Action | Result |\n|---|---|---|---|\n";
  for (const auto& x : c["checks"])
    md << "| " << x["tool"].get<std::string>() << " | " << id_text(x["id"]) << " | " << x["action"].get<std::string>() << " | "
       << x["result"].get<std::string>() << ": " << x["detail"].get<std::string>() << " |\n";
  if (!c["still_holding_the_identity"].empty()) {
    md << "\n## Still holding the identity\n\n";
    for (const auto& s : c["still_holding_the_identity"])
      md << "- " << s["tool"].get<std::string>() << " " << id_text(s["id"]) << ": " << s["why"].get<std::string>() << "\n";
  }
  return md.str();
}

}  // namespace optum
