#include "optum/link.hpp"

#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <unordered_map>

#include "optum/ir.hpp"

// How records are linked (docs/link.md):
//
// 1. Identity keys only. An email address (trimmed, lower-cased; dots and +tags are kept, because
//    for many providers they make a different address), a phone number with its country code
//    (+447797853929), or a declared external id (--key). Names, addresses, totals and dates never
//    link two records, alone or together: two John Smiths at the same address are two people
//    until something that identifies them says otherwise.
// 2. Which fields hold keys: a value must have the shape (an email address, a phone number), and
//    the field's name must say it's the record's own (email, work_email, billing.email,
//    phones[0].number). An email under another name (receipt_email, partner_email, notes) names
//    someone else, or is free text: a reference, never this record's identity. Phones are found by
//    name only: a run of digits could be anything.
// 3. Records sharing a key are linked, transitively (union-find). A key held by two records of one
//    tool can't tell them apart (a household phone, a shared inbox, a duplicate contact), so it
//    links nothing and is reported. A cluster that would still hold two records of one tool is
//    joined only through other tools, by different keys: it's held back as a conflict, whole, for
//    a person to decide; nothing in it is merged silently.
// 4. Every link carries its evidence: the key's kind, its value (or a keyed hash with --redact),
//    and the field it came from on each side.

namespace optum {
namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

std::string norm_name(const std::string& s) {
  std::string out;
  for (char c : s)
    if (std::isalnum(static_cast<unsigned char>(c))) out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

std::string trim(const std::string& s) {
  const auto b = s.find_first_not_of(" \t\r\n");
  if (b == std::string::npos) return "";
  return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

// Ids compare as text: 101 and "101" are the same id.
std::string id_text(const json& v) {
  if (v.is_string()) return trim(v.get<std::string>());
  if (v.is_null()) return "";
  return v.dump();
}

// Words that qualify a field as the record's own (work_email, billing.phone), and objects a
// record keeps its own contact details in. Anything else around an email (receipt_, partner_,
// customer_, owner_, an object named customer or assignee) names another party.
const std::set<std::string> OWN_QUALIFIERS = {
    "",        "primary",  "secondary", "work",     "home",      "personal",  "private", "other",
    "alt",     "alternate", "alternative", "contact", "billing",  "shipping",  "business", "main",
    "preferred", "office",  "direct"};
const std::set<std::string> OWN_CONTAINERS = {
    "billing",  "shipping",      "address",        "addresses",  "profile",    "details",
    "personal", "info",          "contactinfo",    "contactdetails", "attributes", "properties",
    "fields",   "customfields",  "data",           "meta",       "metadata",   "emails",
    "phones",   "phonenumbers",  "emailaddresses", "contact",    "communication"};
const std::vector<std::string> EMAIL_BASES = {"emailaddresses", "emailaddress", "emails", "email", "mail"};
const std::vector<std::string> PHONE_BASES = {"telephonenumber", "phonenumbers", "phonenumber", "mobilenumber", "mobilephone",
                                              "cellnumber", "cellphone", "telephone", "phones", "phone",
                                              "mobile", "cell", "tel", "msisdn"};
const std::set<std::string> LOGIN_NAMES = {"username", "login", "loginname", "userlogin"};

enum class Named { no, own, other };

// Is `n` (a normalised field name) one of `bases`, alone or with a qualifier? With an own
// qualifier (work_email, email2) it's the record's own; with another (receipt_email), a reference.
Named named_as(std::string n, const std::vector<std::string>& bases) {
  while (!n.empty() && std::isdigit(static_cast<unsigned char>(n.back()))) n.pop_back();
  for (const auto& b : bases) {
    if (n.size() < b.size()) continue;
    if (n.compare(0, b.size(), b) == 0) return OWN_QUALIFIERS.count(n.substr(b.size())) ? Named::own : Named::other;
    if (n.compare(n.size() - b.size(), b.size(), b) == 0)
      return OWN_QUALIFIERS.count(n.substr(0, n.size() - b.size())) ? Named::own : Named::other;
  }
  return Named::no;
}

// An email address: trimmed, lower-cased, exactly one @, something before it, a dotted domain
// after it, no spaces or list separators. Nothing cleverer: john.smith@ and johnsmith@, or
// john+shop@, are different addresses for many providers.
std::optional<std::string> email_value(const json& v) {
  if (!v.is_string()) return std::nullopt;
  std::string s = trim(v.get<std::string>());
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  const auto at = s.find('@');
  if (at == std::string::npos || at == 0 || s.find('@', at + 1) != std::string::npos) return std::nullopt;
  const std::string domain = s.substr(at + 1);
  if (domain.size() < 3 || domain.find('.') == std::string::npos || domain.front() == '.' || domain.back() == '.') return std::nullopt;
  for (char c : s)
    if (std::isspace(static_cast<unsigned char>(c)) || c == ',' || c == ';' || c == '<' || c == '>' || c == '"') return std::nullopt;
  return s;
}

// A phone number: digits and the usual separators only. With its country code (+44 ..., 0044 ...)
// it becomes +<digits>; written nationally (07797 853929) it gets --phone-country's code, or else
// it's ambiguous (which country?) and links nothing.
struct Phone {
  bool shaped = false;
  std::string value;  // "+447797853929", or "" when national and no country was given
};
Phone phone_value(const json& v, const std::string& country) {
  std::string s;
  if (v.is_string()) s = trim(v.get<std::string>());
  else if (v.is_number_unsigned() || v.is_number_integer()) s = v.dump();
  else return {};
  // "+44 (0)7700 900123": the trunk prefix in brackets after a country code is dialled only at home.
  if (!s.empty() && s[0] == '+')
    if (const auto t = s.find("(0)"); t != std::string::npos) s.erase(t, 3);
  std::string digits;
  bool plus = false;
  for (std::size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (std::isdigit(static_cast<unsigned char>(c))) digits += c;
    else if (c == '+' && digits.empty() && !plus) plus = true;
    else if (c != ' ' && c != '-' && c != '.' && c != '(' && c != ')' && c != '/') return {};
  }
  if (digits.size() < 6 || digits.size() > 17) return {};
  Phone p{true, ""};
  std::string full;
  if (plus) full = digits;
  else if (digits.rfind("00", 0) == 0) full = digits.substr(2);
  else if (!country.empty()) full = country + (digits.front() == '0' ? digits.substr(1) : digits);
  else return p;
  if (full.size() >= 8 && full.size() <= 15 && full.front() != '0') p.value = "+" + full;
  else p.shaped = false;
  return p;
}

struct KeyRef {
  std::size_t key;
  std::string field;
};
struct Rec {
  std::string tool;
  json id;
  std::string id_text;
  std::vector<KeyRef> keys;
};
struct Key {
  std::string kind, value;
  std::vector<std::pair<std::size_t, std::string>> holders;  // record, field
  bool ambiguous = false;
};
struct FieldUse {
  std::string kind, use;
  std::size_t records = 0;
};

const char* USE_IDENTITY = "identity";
const char* USE_REFERENCE = "reference: names another party, not this record; links nothing";
const char* USE_NATIONAL = "phone without a country code: ambiguous, links nothing (give --phone-country)";
const char* USE_INVALID = "not a valid value for its name: links nothing";

struct UnionFind {
  std::vector<std::size_t> parent;
  explicit UnionFind(std::size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), std::size_t{0}); }
  std::size_t find(std::size_t x) {
    while (parent[x] != x) x = parent[x] = parent[parent[x]];
    return x;
  }
  void join(std::size_t a, std::size_t b) {
    a = find(a);
    b = find(b);
    if (a != b) parent[std::max(a, b)] = std::min(a, b);  // the earliest record is the root
  }
};

class Linker {
 public:
  Linker(const std::vector<LinkSource>& sources, const LinkOptions& opt) : opt_(opt) {
    if (opt_.redact) {
      redact_key_ = opt_.redact_key;
      if (redact_key_.empty()) {
        std::array<unsigned char, 32> k{};
        if (RAND_bytes(k.data(), static_cast<int>(k.size())) != 1) throw IrError("link: no random key for --redact");
        redact_key_.assign(reinterpret_cast<const char*>(k.data()), k.size());
      }
    }
    // A source's tool may itself be dotted ("accounting.invoices"): --key accounting.invoices.partner_id=...
    // splits at the first dot, so it's re-split at the longest source tool that prefixes it.
    std::set<std::string> tools;
    for (const auto& src : sources)
      if (src.data.is_object() && src.data.contains("tool") && src.data["tool"].is_string()) tools.insert(src.data["tool"].get<std::string>());
    for (auto k : opt_.keys) {
      if (!tools.count(k.tool)) {
        const std::string whole = k.tool + "." + k.field;
        std::string best;
        for (const auto& t : tools)
          if (t.size() > best.size() && whole.size() > t.size() + 1 && whole.compare(0, t.size(), t) == 0 && whole[t.size()] == '.') best = t;
        if (!best.empty()) {
          k.tool = best;
          k.field = whole.substr(best.size() + 1);
        }
      }
      declared_[k.tool].push_back(k);
      namespaces_.insert(k.ns);
    }
    for (std::size_t s = 0; s < sources.size(); ++s) read_source(sources[s], s);
    for (const auto& entry : declared_)
      for (const auto& k : entry.second)
        if (!tool_index_.count(k.tool))
          warnings_.push_back("--key " + k.tool + "." + k.field + "=" + k.ns + ": no source has tool " + k.tool);
  }

  // Every record's identity keys as found (email, phone with its country code, declared ids as
  // "NAMESPACE:id"), before any linking: for optum person, which must find every record holding a
  // key, duplicates in one tool included.
  ojson keys_by_record() const {
    ojson out = ojson::array();
    for (const auto& r : recs_) {
      ojson keys = ojson::array();
      for (const auto& k : r.keys) keys.push_back({{"kind", keys_[k.key].kind}, {"value", keys_[k.key].value}, {"field", k.field}});
      out.push_back({{"tool", r.tool}, {"id", r.id}, {"keys", keys}});
    }
    return out;
  }

  ojson run() {
    find_ambiguous();
    UnionFind uf(recs_.size());
    for (const auto& k : keys_)
      if (!k.ambiguous)
        for (std::size_t i = 1; i < k.holders.size(); ++i) uf.join(k.holders[0].first, k.holders[i].first);

    // Components, in the order of their first record.
    std::map<std::size_t, std::vector<std::size_t>> comps;
    for (std::size_t r = 0; r < recs_.size(); ++r) comps[uf.find(r)].push_back(r);
    std::map<std::size_t, ojson> links;  // root -> its links
    for (std::size_t k = 0; k < keys_.size(); ++k) {
      const Key& key = keys_[k];
      if (key.ambiguous || key.holders.size() < 2) continue;
      // A star from the first holder: every holder is connected, and each link names both fields.
      auto& l = links[uf.find(key.holders[0].first)];
      if (l.is_null()) l = ojson::array();
      for (std::size_t i = 1; i < key.holders.size(); ++i)
        l.push_back({{"key", key.kind},
                     {"value", shown(key)},
                     {"a", side(key.holders[0].first, key.holders[0].second)},
                     {"b", side(key.holders[i].first, key.holders[i].second)}});
    }

    cluster_of_.assign(recs_.size(), -1);
    held_in_.assign(recs_.size(), -1);
    ojson clusters = ojson::array(), unlinked = ojson::array();
    for (const auto& [root, members] : comps) {
      if (members.size() == 1) {
        unlinked.push_back(unlinked_entry(members[0]));
        continue;
      }
      std::map<std::string, std::vector<std::size_t>> by_tool;
      for (auto r : members) by_tool[recs_[r].tool].push_back(r);
      ojson twice = ojson::array();
      for (const auto& [tool, rs] : by_tool)
        if (rs.size() > 1) {
          ojson ids = ojson::array();
          for (auto r : rs) ids.push_back(ref(r));
          twice.push_back({{"tool", tool}, {"records", ids}});
        }
      ojson recs = ojson::array();
      for (auto r : members) recs.push_back(ref(r));
      if (!twice.empty()) {
        // Joined only through other tools, by different keys: one of those keys is wrong (a
        // shared phone, a reused address), and nothing here says which. Held back, whole.
        const std::string id = "K" + std::to_string(conflicts_.size() + 1);
        for (auto r : members) held_in_[r] = static_cast<long>(conflicts_.size());
        conflicts_.push_back({{"conflict", id},
                              {"type", "joins records of one tool"},
                              {"why", "these records connect only through other tools' records, by different keys, and "
                                      "would put two records of one tool in one person; not merged, held for a person to decide"},
                              {"same_tool", twice},
                              {"records", recs},
                              {"links", links[root]}});
        continue;
      }
      const std::string id = "C" + std::to_string(clusters.size() + 1);
      for (auto r : members) cluster_of_[r] = static_cast<long>(clusters.size());
      clusters.push_back({{"cluster", id}, {"records", recs}, {"links", links[root]}});
    }

    ojson report;
    report["link_version"] = "0.1";
    report["rules"] =
        "Linked only by a shared identity key: an email address (trimmed, lower-cased), a phone number with its country "
        "code, or a declared external id. Names, addresses, totals and dates never link. A key on two records of one tool "
        "links nothing; a cluster that would hold two records of one tool is held as a conflict.";
    report["redacted"] = opt_.redact;
    ojson sources = ojson::array();
    for (const auto& s : sources_) sources.push_back(s);
    report["sources"] = sources;

    std::size_t linked = 0, held = 0;
    for (std::size_t r = 0; r < recs_.size(); ++r) {
      linked += cluster_of_[r] >= 0;
      held += held_in_[r] >= 0;
    }
    report["counts"] = {{"records", recs_.size()},
                        {"clusters", clusters.size()},
                        {"linked_records", linked},
                        {"unlinked_records", unlinked.size()},
                        {"held_in_conflicts", held},
                        {"conflicts", conflicts_.size()}};
    report["by_tool"] = by_tool();
    report["places"] = places(clusters, unlinked);
    report["clusters"] = clusters;
    report["conflicts"] = conflicts_;
    report["unlinked"] = unlinked;
    if (!warnings_.empty()) report["warnings"] = warnings_;
    if (opt_.truth) report["score"] = score(*opt_.truth);
    return report;
  }

 private:
  // Places a person is kept: for each person as far as identity shows (a cluster, or a record linked
  // to nothing), the number of tools holding them. A record linked to nothing counts as one person in
  // one tool, so this is a lower bound where keys are missing; records held in conflicts are left out
  // and counted.
  ojson places(const ojson& clusters, const ojson& unlinked) const {
    std::map<std::size_t, std::size_t> by;
    std::vector<std::size_t> per;
    for (const auto& cl : clusters) {
      std::set<std::string> tools;
      for (const auto& r : cl["records"]) tools.insert(r["tool"].get<std::string>());
      per.push_back(tools.size());
    }
    for (std::size_t i = 0; i < unlinked.size(); ++i) per.push_back(1);
    std::size_t held = 0;
    for (std::size_t r = 0; r < recs_.size(); ++r) held += held_in_[r] >= 0;
    for (auto n : per) ++by[n];
    std::sort(per.begin(), per.end());
    ojson dist = ojson::object();
    std::size_t more = 0;
    for (const auto& [n, k] : by) {
      dist[std::to_string(n)] = k;
      if (n > 1) more += k;
    }
    return {{"people", per.size()},
            {"by_systems", dist},
            {"median", per.empty() ? 0 : per[per.size() / 2]},
            {"max", per.empty() ? 0 : per.back()},
            {"in_more_than_one", more},
            {"records_held_in_conflicts", held},
            {"rule", "a person is a cluster, or a record linked to nothing (one tool): a lower bound where identity keys "
                     "are missing; records held in conflicts are left out"}};
  }
  void read_source(const LinkSource& src, std::size_t s) {
    const std::string where = src.file.empty() ? "source " + std::to_string(s + 1) : src.file;
    if (!src.data.is_object() || !src.data.contains("tool") || !src.data["tool"].is_string())
      throw IrError(where + ": needs {\"tool\": \"<name>\", \"records\": [...]}");
    if (!src.data.contains("records") || !src.data["records"].is_array()) throw IrError(where + ": \"records\" must be an array");
    const std::string tool = src.data["tool"].get<std::string>();
    if (!tool_index_.count(tool)) {
      tool_index_[tool] = tools_.size();
      tools_.push_back(tool);
      fields_[tool];
    }
    sources_.push_back({{"file", src.file}, {"tool", tool}, {"records", src.data["records"].size()}});
    std::size_t n = 0;
    for (const auto& r : src.data["records"]) {
      ++n;
      if (!r.is_object()) throw IrError(where + ": record " + std::to_string(n) + " is not an object");
      Rec rec;
      rec.tool = tool;
      rec.id = r.contains("id") ? r["id"] : json(nullptr);
      rec.id_text = id_text(rec.id);
      if (rec.id_text.empty()) {
        rec.id_text = "#" + std::to_string(n);
        rec.id = rec.id_text;
        if (warned_noid_.insert(tool).second) warnings_.push_back(tool + ": records without an id are named by position (#1, #2...)");
      }
      const std::string label = tool + '\x1f' + rec.id_text;
      if (!rec_index_.emplace(label, recs_.size()).second) {
        warnings_.push_back(tool + ": id " + rec.id_text + " appears more than once; the later record is " + rec.id_text + "#" + std::to_string(n));
        rec.id_text += "#" + std::to_string(n);
        rec.id = rec.id_text;
        rec_index_.emplace(tool + '\x1f' + rec.id_text, recs_.size());
      }
      const std::size_t ri = recs_.size();
      recs_.push_back(rec);

      // Declared ids: the tool's own id in its namespace, and fields that hold another's.
      if (namespaces_.count(tool) && r.contains("id")) add_key(ri, "id", tool + ":" + recs_[ri].id_text, "id");
      std::set<std::string> declared_paths;
      if (auto d = declared_.find(tool); d != declared_.end())
        for (const auto& k : d->second) {
          declared_paths.insert(k.field);
          const json* v = &r;
          std::stringstream ss(k.field);
          for (std::string part; std::getline(ss, part, '.') && v;)
            v = v->is_object() && v->contains(part) ? &(*v)[part] : nullptr;
          if (!v || v->is_object() || v->is_array()) continue;
          const std::string t = id_text(*v);
          if (!t.empty()) add_key(ri, "id", k.ns + ":" + t, k.field);
        }
      std::set<std::string> counted;  // a field counted once per record
      for (auto it = r.begin(); it != r.end(); ++it)
        if (it.key() != "id" && !declared_paths.count(it.key())) walk(ri, it.value(), {it.key()}, it.key(), it.key(), declared_paths, counted);
    }
  }

  // Every field, nested objects and arrays included. `names` are the object keys from the
  // record down (array positions left out); `shown` is the field as the evidence names it.
  void walk(std::size_t ri, const json& v, std::vector<std::string> names, const std::string& shown,
            const std::string& generic, const std::set<std::string>& declared, std::set<std::string>& counted) {
    if (names.size() > 32) return;
    if (v.is_object()) {
      for (auto it = v.begin(); it != v.end(); ++it) {
        const std::string sub = shown + "." + it.key();
        if (declared.count(sub)) continue;
        auto n = names;
        n.push_back(it.key());
        walk(ri, it.value(), n, sub, generic + "." + it.key(), declared, counted);
      }
      return;
    }
    if (v.is_array()) {
      for (std::size_t i = 0; i < v.size(); ++i)
        walk(ri, v[i], names, shown + "[" + std::to_string(i) + "]", generic + "[]", declared, counted);
      return;
    }
    // The name that says what the value is: the field's own, or for a {"type": "work",
    // "number": "..."} inside phones[], the list's.
    std::size_t leaf = names.size() - 1;
    const std::string own = norm_name(names[leaf]);
    if ((own == "value" || own == "number" || own == "address" || own == "addr") && leaf > 0) --leaf;
    const std::string name = norm_name(names[leaf]);
    // Inside an object that isn't the record's own (customer, partner, assignee): another party.
    bool inside_other = false;
    for (std::size_t i = 0; i < leaf; ++i) {
      const std::string a = norm_name(names[i]);
      if (!OWN_CONTAINERS.count(a) && !OWN_QUALIFIERS.count(a) && named_as(a, EMAIL_BASES) != Named::own &&
          named_as(a, PHONE_BASES) != Named::own)
        inside_other = true;
    }
    const Named as_email = named_as(name, EMAIL_BASES);
    const Named as_phone = named_as(name, PHONE_BASES);
    if (auto e = email_value(v)) {
      const bool own_field = (as_email == Named::own || LOGIN_NAMES.count(name)) && !inside_other;
      note(ri, generic, "email", own_field ? USE_IDENTITY : USE_REFERENCE, counted);
      if (own_field) add_key(ri, "email", *e, shown);
      return;
    }
    if (as_phone != Named::no) {
      if (v.is_null() || (v.is_string() && trim(v.get<std::string>()).empty())) return;
      const Phone p = phone_value(v, opt_.phone_country);
      const bool own_field = as_phone == Named::own && !inside_other;
      if (!p.shaped) note(ri, generic, "phone", USE_INVALID, counted);
      else if (!own_field) note(ri, generic, "phone", USE_REFERENCE, counted);
      else if (p.value.empty()) note(ri, generic, "phone", USE_NATIONAL, counted);
      else {
        note(ri, generic, "phone", USE_IDENTITY, counted);
        add_key(ri, "phone", p.value, shown);
      }
      return;
    }
    if (as_email != Named::no && v.is_string() && !trim(v.get<std::string>()).empty())
      note(ri, generic, "email", USE_INVALID, counted);
  }

  void note(std::size_t ri, const std::string& field, const std::string& kind, const std::string& use, std::set<std::string>& counted) {
    auto& list = fields_[recs_[ri].tool];
    auto it = std::find_if(list.begin(), list.end(), [&](const auto& f) { return f.first == field && f.second.use == use; });
    if (it == list.end()) {
      list.push_back({field, FieldUse{kind, use, 0}});
      it = std::prev(list.end());
    }
    if (counted.insert(field + '\x1f' + use).second) ++it->second.records;
  }

  void add_key(std::size_t ri, const std::string& kind, const std::string& value, const std::string& field) {
    const std::string k = kind + '\x1f' + value;
    auto [it, fresh] = key_index_.emplace(k, keys_.size());
    if (fresh) keys_.push_back({kind, value, {}, false});
    Key& key = keys_[it->second];
    if (!key.holders.empty() && key.holders.back().first == ri) return;  // the same key twice in one record
    key.holders.push_back({ri, field});
    recs_[ri].keys.push_back({it->second, field});
  }

  // A key held by two records of one tool can't tell them apart: within that tool it isn't one
  // person's. It links nothing (not even to other tools: which of the two would it be?).
  void find_ambiguous() {
    for (auto& key : keys_) {
      // A role address (info@, sales@) is a mailbox several people share: never one person's identity.
      if (key.kind == "email" && shared_mailbox(key.value)) {
        key.ambiguous = true;
        ojson ids = ojson::array();
        for (const auto& [r, f] : key.holders) ids.push_back(ref(r));
        if (key.holders.size() > 1)
          conflicts_.push_back({{"conflict", "K" + std::to_string(conflicts_.size() + 1)},
                                {"type", "a shared mailbox"},
                                {"why", "a role address (" + key.value.substr(0, key.value.find('@')) +
                                            "@) is used by several people: it links nothing; a person decides"},
                                {"key", key.kind},
                                {"value", shown(key)},
                                {"records", ids}});
        continue;
      }
      std::map<std::string, std::vector<std::size_t>> by_tool;
      for (const auto& [r, f] : key.holders) by_tool[recs_[r].tool].push_back(r);
      for (const auto& [tool, rs] : by_tool) {
        if (rs.size() < 2) continue;
        key.ambiguous = true;
        ojson ids = ojson::array();
        for (auto r : rs) ids.push_back(ref(r));
        conflicts_.push_back({{"conflict", "K" + std::to_string(conflicts_.size() + 1)},
                              {"type", "key on several records of one tool"},
                              {"why", "within " + tool + " this " + key.kind +
                                          " can't tell these records apart (a shared or reused key, or a duplicate); it links nothing"},
                              {"key", key.kind},
                              {"value", shown(key)},
                              {"tool", tool},
                              {"records", ids}});
      }
    }
  }

  std::string shown(const Key& k) const { return shown(k.kind, k.value); }
  std::string shown(const std::string& kind, const std::string& value) const {
    if (!opt_.redact) return value;
    const std::string msg = kind + ":" + value;
    std::array<unsigned char, 32> mac{};
    unsigned int len = 0;
    HMAC(EVP_sha256(), redact_key_.data(), static_cast<int>(redact_key_.size()), reinterpret_cast<const unsigned char*>(msg.data()),
         msg.size(), mac.data(), &len);
    std::string hex = "h:";
    char buf[3];
    for (std::size_t i = 0; i < 6; ++i) {
      std::snprintf(buf, sizeof buf, "%02x", mac[i]);
      hex += buf;
    }
    return hex;
  }

  ojson ref(std::size_t r) const { return {{"tool", recs_[r].tool}, {"id", recs_[r].id}}; }
  ojson side(std::size_t r, const std::string& field) const {
    return {{"tool", recs_[r].tool}, {"id", recs_[r].id}, {"field", field}};
  }
  ojson keys_of(std::size_t r) const {
    ojson out = ojson::array();
    for (const auto& k : recs_[r].keys)
      out.push_back({{"key", keys_[k.key].kind}, {"value", shown(keys_[k.key])}, {"field", k.field}});
    return out;
  }

  std::string why_unlinked(std::size_t r) const {
    if (recs_[r].keys.empty()) return "no identity key";
    for (const auto& k : recs_[r].keys)
      if (keys_[k.key].ambiguous) return "its shared key is on several records of one tool (see conflicts)";
    return "no other record shares its keys";
  }
  ojson unlinked_entry(std::size_t r) const {
    ojson e = ref(r);
    e["why"] = why_unlinked(r);
    return e;
  }

  ojson by_tool() const {
    ojson out = ojson::object();
    for (const auto& tool : tools_) {
      std::size_t n = 0, keyed = 0, linked = 0, held = 0;
      for (std::size_t r = 0; r < recs_.size(); ++r) {
        if (recs_[r].tool != tool) continue;
        ++n;
        keyed += !recs_[r].keys.empty();
        linked += cluster_of_[r] >= 0;
        held += held_in_[r] >= 0;
      }
      ojson fields = ojson::array();
      for (const auto& [f, u] : fields_.at(tool))
        fields.push_back({{"field", f}, {"kind", u.kind}, {"use", u.use}, {"records", u.records}});
      out[tool] = {{"records", n}, {"with_identity_key", keyed}, {"linked", linked}, {"held_in_conflicts", held},
                   {"unlinked", n - linked - held}, {"fields", fields}};
    }
    return out;
  }

  // Pairwise precision and recall against a ground truth ({"people": {person: [{tool, id}]}}),
  // over the records both have, of the tools in the sources. A pair is two records in one
  // cluster. A false link is the serious error; a miss is an abstention.
  ojson score(const json& truth) const {
    if (!truth.is_object() || !truth.contains("people") || !truth["people"].is_object())
      throw IrError("--truth: needs {\"people\": {person: [{\"tool\", \"id\"}, ...]}}");
    std::vector<std::string> person_of(recs_.size());
    std::map<std::string, std::vector<std::size_t>> people;
    std::size_t truth_records = 0, truth_missing = 0;
    for (auto it = truth["people"].begin(); it != truth["people"].end(); ++it) {
      for (const auto& x : it.value()) {
        if (!x.is_object() || !x.contains("tool") || !tool_index_.count(x["tool"].get<std::string>())) continue;
        ++truth_records;
        auto found = rec_index_.find(x["tool"].get<std::string>() + '\x1f' + id_text(x.value("id", json())));
        if (found == rec_index_.end()) {
          ++truth_missing;
          continue;
        }
        person_of[found->second] = it.key();
        people[it.key()].push_back(found->second);
      }
    }
    auto pair_key = [](std::size_t a, std::size_t b) { return std::make_pair(std::min(a, b), std::max(a, b)); };
    std::set<std::pair<std::size_t, std::size_t>> truth_pairs, linked_pairs;
    for (const auto& [p, rs] : people)
      for (std::size_t i = 0; i < rs.size(); ++i)
        for (std::size_t j = i + 1; j < rs.size(); ++j) truth_pairs.insert(pair_key(rs[i], rs[j]));
    std::map<long, std::vector<std::size_t>> clusters;
    for (std::size_t r = 0; r < recs_.size(); ++r)
      if (cluster_of_[r] >= 0 && !person_of[r].empty()) clusters[cluster_of_[r]].push_back(r);
    for (const auto& [c, rs] : clusters)
      for (std::size_t i = 0; i < rs.size(); ++i)
        for (std::size_t j = i + 1; j < rs.size(); ++j) linked_pairs.insert(pair_key(rs[i], rs[j]));

    struct Tally {
      std::size_t truth = 0, linked = 0, correct = 0;
    };
    std::map<std::string, Tally> per_pair;
    auto tools_of = [&](const std::pair<std::size_t, std::size_t>& p) {
      std::string a = recs_[p.first].tool, b = recs_[p.second].tool;
      if (b < a) std::swap(a, b);
      return a + " + " + b;
    };
    std::size_t correct = 0;
    ojson false_links = ojson::array();
    for (const auto& p : linked_pairs) {
      auto& t = per_pair[tools_of(p)];
      ++t.linked;
      if (truth_pairs.count(p)) {
        ++correct;
        ++t.correct;
        continue;
      }
      ojson a = ref(p.first), b = ref(p.second);
      a["person"] = person_of[p.first];
      b["person"] = person_of[p.second];
      a["keys"] = keys_of(p.first);
      b["keys"] = keys_of(p.second);
      false_links.push_back({{"cluster", "C" + std::to_string(cluster_of_[p.first] + 1)}, {"a", a}, {"b", b}});
    }
    ojson misses = ojson::array();
    std::map<std::string, std::size_t> miss_reasons;
    for (const auto& p : truth_pairs) {
      ++per_pair[tools_of(p)].truth;
      if (linked_pairs.count(p)) continue;
      std::string why;
      if (held_in_[p.first] >= 0 || held_in_[p.second] >= 0) why = "held back in a conflict";
      else if (recs_[p.first].keys.empty() || recs_[p.second].keys.empty()) why = "a record has no identity key";
      else if (why_unlinked(p.first).find("several") != std::string::npos || why_unlinked(p.second).find("several") != std::string::npos)
        why = "the shared key is on several records of one tool";
      else why = "no shared identity key";
      ++miss_reasons[why];
      if (misses.size() >= opt_.miss_sample) continue;
      ojson a = ref(p.first), b = ref(p.second);
      a["keys"] = keys_of(p.first);
      b["keys"] = keys_of(p.second);
      misses.push_back({{"person", person_of[p.first]}, {"why", why}, {"a", a}, {"b", b}});
    }
    auto ratio = [](std::size_t num, std::size_t den) -> ojson {
      if (den == 0) return nullptr;
      return std::round(static_cast<double>(num) / static_cast<double>(den) * 10000.0) / 10000.0;
    };
    ojson pairs = ojson::array();
    for (const auto& [tp, t] : per_pair)
      pairs.push_back({{"tools", tp}, {"truth_pairs", t.truth}, {"linked_pairs", t.linked}, {"correct", t.correct},
                       {"precision", ratio(t.correct, t.linked)}, {"recall", ratio(t.correct, t.truth)}});
    ojson reasons = ojson::object();
    for (const auto& [w, n] : miss_reasons) reasons[w] = n;

    ojson s;
    s["scored_records"] = std::accumulate(people.begin(), people.end(), std::size_t{0},
                                          [](std::size_t a, const auto& p) { return a + p.second.size(); });
    s["truth_records_not_in_sources"] = truth_missing;
    s["truth_records_of_these_tools"] = truth_records;
    s["truth_pairs"] = truth_pairs.size();
    s["linked_pairs"] = linked_pairs.size();
    s["correct_pairs"] = correct;
    s["precision"] = ratio(correct, linked_pairs.size());
    s["recall"] = ratio(correct, truth_pairs.size());
    s["false_links"] = false_links;
    s["misses"] = truth_pairs.size() - correct;
    s["miss_reasons"] = reasons;
    s["miss_sample"] = misses;
    s["by_tool_pair"] = pairs;
    s["traps"] = traps(truth, people);
    return s;
  }

  // The ground truth's planted traps, when it names them (testco/README.md, "The data").
  ojson traps(const json& truth, const std::map<std::string, std::vector<std::size_t>>& people) const {
    ojson out = ojson::object();
    if (!truth.contains("traps") || !truth["traps"].is_object()) return out;
    const json& t = truth["traps"];
    auto where = [&](std::size_t r) -> std::string {
      if (cluster_of_[r] >= 0) return "C" + std::to_string(cluster_of_[r] + 1);
      if (held_in_[r] >= 0) return "held";
      return "unlinked:" + recs_[r].tool + ":" + recs_[r].id_text;
    };
    if (t.contains("two_people_one_name") && t["two_people_one_name"].is_array() && t["two_people_one_name"].size() == 2) {
      const std::string p0 = t["two_people_one_name"][0].get<std::string>(), p1 = t["two_people_one_name"][1].get<std::string>();
      std::set<long> c0;
      for (auto r : people.count(p0) ? people.at(p0) : std::vector<std::size_t>{})
        if (cluster_of_[r] >= 0) c0.insert(cluster_of_[r]);
      bool joined = false;
      for (auto r : people.count(p1) ? people.at(p1) : std::vector<std::size_t>{})
        if (cluster_of_[r] >= 0 && c0.count(cluster_of_[r])) joined = true;
      out["two_people_one_name"] = {{"people", {p0, p1}}, {"ever_linked", joined}, {"result", joined ? "WRONG: linked" : "right: never linked"}};
    }
    if (t.contains("one_person_two_emails") && t["one_person_two_emails"].is_string()) {
      const std::string p = t["one_person_two_emails"].get<std::string>();
      std::set<std::string> groups;
      std::size_t n = 0;
      for (auto r : people.count(p) ? people.at(p) : std::vector<std::size_t>{}) {
        groups.insert(where(r));
        ++n;
      }
      out["one_person_two_emails"] = {{"person", p}, {"records", n}, {"groups", groups.size()},
                                      {"result", groups.size() == 1 ? "right: one cluster" : "split: a recall miss, not a false link"}};
    }
    return out;
  }

  const LinkOptions& opt_;
  std::string redact_key_;
  std::map<std::string, std::vector<LinkKey>> declared_;
  std::set<std::string> namespaces_;
  std::vector<std::string> tools_;
  std::map<std::string, std::size_t> tool_index_;
  std::map<std::string, std::vector<std::pair<std::string, FieldUse>>> fields_;
  std::vector<Rec> recs_;
  std::unordered_map<std::string, std::size_t> rec_index_;
  std::vector<Key> keys_;
  std::unordered_map<std::string, std::size_t> key_index_;
  std::vector<long> cluster_of_, held_in_;
  ojson conflicts_ = ojson::array();
  ojson sources_ = ojson::array();
  std::vector<std::string> warnings_;
  std::set<std::string> warned_noid_;
};

std::string pct(const ojson& v) {
  if (v.is_null()) return "n/a";
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.2f%%", v.get<double>() * 100.0);
  return buf;
}

std::string rec_text(const ojson& r) {
  return r["tool"].get<std::string>() + " " + (r["id"].is_string() ? r["id"].get<std::string>() : r["id"].dump());
}

}  // namespace

LinkKey parse_link_key(const std::string& spec) {
  const auto dot = spec.find('.');
  const auto eq = spec.find('=');
  if (dot == std::string::npos || eq == std::string::npos || dot == 0 || eq < dot + 2 || eq + 1 >= spec.size())
    throw IrError("--key " + spec + ": expected TOOL.FIELD=NAMESPACE (e.g. crm.shop_customer_id=shop)");
  return {spec.substr(0, dot), spec.substr(dot + 1, eq - dot - 1), spec.substr(eq + 1)};
}

ojson link_records(const std::vector<LinkSource>& sources, const LinkOptions& opt) {
  if (sources.empty()) throw IrError("link: give one or more sources");
  return Linker(sources, opt).run();
}

bool shared_mailbox(const std::string& email) {
  static const std::set<std::string> roles = {
      "info", "sales", "support", "admin", "administrator", "office", "hello", "hi", "contact", "contacts", "billing", "accounts",
      "accounting", "finance", "invoices", "invoice", "noreply", "no-reply", "donotreply", "do-not-reply", "team", "help", "helpdesk",
      "orders", "order", "enquiries", "enquiry", "inquiries", "inquiry", "service", "services", "customerservice", "customercare", "care",
      "mail", "email", "webmaster", "postmaster", "hostmaster", "abuse", "security", "privacy", "legal", "hr", "jobs", "careers",
      "recruiting", "marketing", "press", "media", "news", "newsletter", "reception", "frontdesk", "bookings", "booking",
      "reservations", "appointments", "shop", "store", "team", "staff", "all", "everyone", "ops", "operations", "it", "tech"};
  const auto at = email.find('@');
  if (at == std::string::npos) return false;
  std::string local = email.substr(0, at);
  for (auto& c : local) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (const auto plus = local.find('+'); plus != std::string::npos) local.resize(plus);  // sales+eu@
  return roles.count(local) > 0;
}

ojson identity_keys(const std::vector<LinkSource>& sources, const LinkOptions& opt) {
  return Linker(sources, opt).keys_by_record();
}

std::string link_markdown(const ojson& r) {
  std::ostringstream md;
  const auto& c = r["counts"];
  md << "# Optum link\n\n";
  md << c["records"].get<std::size_t>() << " records from " << r["sources"].size() << " sources: " << c["clusters"].get<std::size_t>()
     << " clusters (" << c["linked_records"].get<std::size_t>() << " records), " << c["unlinked_records"].get<std::size_t>()
     << " unlinked, " << c["held_in_conflicts"].get<std::size_t>() << " held in " << c["conflicts"].get<std::size_t>()
     << " conflicts.\n\n";
  md << r["rules"].get<std::string>() << (r["redacted"].get<bool>() ? " Key values are redacted (keyed hash)." : "") << "\n\n";

  if (r.contains("places")) {
    const auto& pl = r["places"];
    md << "## Places a person is kept\n\n" << pl["people"].get<std::size_t>() << " people: median " << pl["median"].get<std::size_t>()
       << " tools each, at most " << pl["max"].get<std::size_t>() << "; " << pl["in_more_than_one"].get<std::size_t>()
       << " in more than one (by number of tools:";
    for (auto it = pl["by_systems"].begin(); it != pl["by_systems"].end(); ++it) md << " " << it.key() << ": " << it.value();
    md << "). " << pl["rule"].get<std::string>() << ".\n\n";
  }
  md << "## By tool\n\n| Tool | Records | With a key | Linked | Unlinked | Held | Fields |\n|---|---|---|---|---|---|---|\n";
  for (auto it = r["by_tool"].begin(); it != r["by_tool"].end(); ++it) {
    const auto& t = it.value();
    std::string fields;
    for (const auto& f : t["fields"]) {
      const std::string use = f["use"].get<std::string>();
      fields += (fields.empty() ? "" : "; ") + std::string("`") + f["field"].get<std::string>() + "` " + f["kind"].get<std::string>() + " (" +
                (use == "identity" ? "identity" : use.substr(0, use.find(':'))) + ")";
    }
    md << "| " << it.key() << " | " << t["records"] << " | " << t["with_identity_key"] << " | " << t["linked"] << " | "
       << t["unlinked"] << " | " << t["held_in_conflicts"] << " | " << (fields.empty() ? "none" : fields) << " |\n";
  }

  md << "\n## Conflicts\n\n";
  if (r["conflicts"].empty()) md << "None.\n";
  std::size_t shown = 0;
  for (const auto& k : r["conflicts"]) {
    if (++shown > 20) {
      md << "- ... " << (r["conflicts"].size() - 20) << " more in the JSON report\n";
      break;
    }
    std::string recs;
    for (const auto& x : k["records"]) recs += (recs.empty() ? "" : ", ") + rec_text(x);
    md << "- **" << k["conflict"].get<std::string>() << "** " << k["type"].get<std::string>();
    if (k.contains("key")) md << " (" << k["key"].get<std::string>() << " `" << k["value"].get<std::string>() << "`)";
    md << ": " << recs << ". " << k["why"].get<std::string>() << ".\n";
  }

  md << "\n## Example clusters\n\n";
  shown = 0;
  for (const auto& cl : r["clusters"]) {
    if (++shown > 3) break;
    md << "**" << cl["cluster"].get<std::string>() << "**\n";
    for (const auto& l : cl["links"])
      md << "- " << rec_text(l["a"]) << " `" << l["a"]["field"].get<std::string>() << "` = " << rec_text(l["b"]) << " `"
         << l["b"]["field"].get<std::string>() << "`: " << l["key"].get<std::string>() << " `" << l["value"].get<std::string>() << "`\n";
    md << "\n";
  }
  if (r["clusters"].empty()) md << "None.\n";

  if (r.contains("score")) {
    const auto& s = r["score"];
    md << "## Score against the ground truth\n\n";
    md << "Pairwise, over the " << s["scored_records"] << " records in both the truth and the sources: precision **"
       << pct(s["precision"]) << "** (" << s["correct_pairs"] << " of " << s["linked_pairs"] << " linked pairs right), recall **"
       << pct(s["recall"]) << "** (" << s["correct_pairs"] << " of " << s["truth_pairs"] << " true pairs).\n\n";
    if (!s["traps"].empty()) {
      md << "Traps:\n";
      for (auto it = s["traps"].begin(); it != s["traps"].end(); ++it)
        md << "- " << it.key() << ": " << it.value()["result"].get<std::string>() << "\n";
      md << "\n";
    }
    md << "| Tools | True pairs | Linked | Right | Precision | Recall |\n|---|---|---|---|---|---|\n";
    for (const auto& p : s["by_tool_pair"])
      md << "| " << p["tools"].get<std::string>() << " | " << p["truth_pairs"] << " | " << p["linked_pairs"] << " | " << p["correct"]
         << " | " << pct(p["precision"]) << " | " << pct(p["recall"]) << " |\n";
    md << "\n### False links\n\n";
    if (s["false_links"].empty()) md << "None.\n";
    for (const auto& f : s["false_links"])
      md << "- " << f["cluster"].get<std::string>() << ": " << rec_text(f["a"]) << " (" << f["a"]["person"].get<std::string>() << ") and "
         << rec_text(f["b"]) << " (" << f["b"]["person"].get<std::string>() << ")\n";
    md << "\n### Misses\n\n";
    if (s["miss_reasons"].empty()) md << "None.\n";
    for (auto it = s["miss_reasons"].begin(); it != s["miss_reasons"].end(); ++it) md << "- " << it.key() << ": " << it.value() << " pairs\n";
    if (!s["miss_sample"].empty()) md << "\nA sample:\n\n";
    for (const auto& m : s["miss_sample"]) {
      auto keys = [](const ojson& side) {
        std::string k;
        for (const auto& x : side["keys"])
          k += (k.empty() ? "" : ", ") + x["key"].get<std::string>() + " `" + x["value"].get<std::string>() + "`";
        return k.empty() ? std::string("no key") : k;
      };
      md << "- " << m["person"].get<std::string>() << ": " << rec_text(m["a"]) << " [" << keys(m["a"]) << "] and " << rec_text(m["b"])
         << " [" << keys(m["b"]) << "]: " << m["why"].get<std::string>() << "\n";
    }
  }
  if (r.contains("warnings")) {
    md << "\n## Warnings\n\n";
    for (const auto& w : r["warnings"]) md << "- " << w.get<std::string>() << "\n";
  }
  return md.str();
}

}  // namespace optum
