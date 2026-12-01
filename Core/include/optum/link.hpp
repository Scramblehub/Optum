#pragma once
// optum link: records about the same real-world person, linked across tools' exports by identity
// only, never by coincidence (docs/link.md; docs/ROADMAP.md, Phase 3, "Records match by
// identity").
//
// A source is one tool's export: {"tool": "<name>", "records": [{"id": ..., <fields>...}, ...]}.
// Two records link only when they share an identity key: an email address (trimmed and
// lower-cased, nothing more), a phone number with its country code, or a declared external id
// (--key). Names, addresses, totals and dates never link anything. Links are transitive, but a
// key held by two records of one tool can't tell them apart, so it links nothing, and a cluster
// that would still hold two records of one tool is held back as a conflict for a person to
// decide. Every link carries its evidence: the key, its value, and the field on each side.

#include <cstddef>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace optum {

// --key TOOL.FIELD=NAMESPACE: FIELD (dotted for nested objects) in TOOL's records holds an id of
// NAMESPACE. When NAMESPACE is a source's tool, that tool's records carry their own "id" in it, so
// the field links to them; two fields declared with the same namespace link to each other.
struct LinkKey {
  std::string tool, field, ns;
};
LinkKey parse_link_key(const std::string& spec);  // throws IrError when it isn't TOOL.FIELD=NAMESPACE

struct LinkSource {
  std::string file;      // for messages and the report
  nlohmann::json data;   // {"tool", "records"}
};

struct LinkOptions {
  std::vector<LinkKey> keys;
  // Digits of a country code (e.g. "44"). Phone numbers written without one ("07797 853929") get
  // it; without this option they are ambiguous and link nothing.
  std::string phone_country;
  // Key values in the output become a short keyed hash (HMAC-SHA256 with redact_key), so the
  // report can be shared; the same key gives the same hashes across runs. An empty key: random.
  bool redact = false;
  std::string redact_key;
  // Ground truth for scoring (testco/data/ground_truth.json's shape): tests only.
  std::optional<nlohmann::json> truth;
  std::size_t miss_sample = 20;
};

nlohmann::ordered_json link_records(const std::vector<LinkSource>& sources, const LinkOptions& opt);
std::string link_markdown(const nlohmann::ordered_json& report);

// A role address (info@, sales@, support@, billing@, noreply@...): a mailbox several people share,
// never one person's identity. It links nothing, and optum person asks about it rather than erasing.
bool shared_mailbox(const std::string& email);

// Each record's identity keys, found and normalised as link_records does, with no linking:
// [{"tool", "id", "keys": [{"kind": "email"|"phone"|"id", "value", "field"}]}], in source order.
nlohmann::ordered_json identity_keys(const std::vector<LinkSource>& sources, const LinkOptions& opt);

}  // namespace optum
