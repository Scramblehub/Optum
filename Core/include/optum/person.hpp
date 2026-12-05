#pragma once
// optum person: one person's data, across every tool, for a personal data request (access, or
// erasure): docs/person-requests.md; docs/plans/phase3.md, "Personal data".
//
// The request is an identity (an email address, a phone number). Every record holding it is the
// person's, duplicates in one tool included (unlike optum link, which links nothing through a key
// two records of one tool share: for erasure, missing a duplicate contact is the failure). Records
// that point at one of theirs through a declared id (--key: an invoice's partner) are theirs too.
// A record that only shares another key with one of theirs (the phone on their shop record) may be
// someone else's, a family member's: it's "ask", never erased on a guess.
//
// Two outputs, kept apart:
//   the export   every one of the person's records, whole: what an access request returns;
//   the plan     the records by tool and id, each with its action and why, no values: what two
//                people approve (optum audit approve) before the erasure runs.
// Each record's action comes from rules the customer writes per source: delete, anonymise (these
// fields), or keep (records the law says to keep). A regulated source is never deleted. A source
// without a rule is "ask". Optum erases nothing itself: the plan is carried out by each system's
// adapter, and `verify` checks the systems afterwards.
//
// Duplicate ids: a tool whose rows share an id names the later ones "<id>#<row>" (as optum link does), so
// the export gives each its own row. The plan marks such records "duplicate_id": rows' positions move as
// rows are deleted, so `verify` never reports one "ok" by its id; only a deletion with no row of that id
// left is certain. The rest are checked by hand (the check says so).

#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "optum/link.hpp"

namespace optum {

struct PersonInputs {
  std::vector<LinkSource> sources;   // each tool's export, as optum link reads them
  LinkOptions link;                  // declared ids (--key), --phone-country
  std::string email, phone;          // the request's identity: one or both
  nlohmann::json rules;              // {"sources": {"<tool>": {"action", "fields", "set", "regulated", "why", "keep_for"}}}
  // A person's decisions on records found as "ask": "TOOL:ID" -> true (theirs: its rule applies) or
  // false (not theirs: left out of the plan, and listed as decided).
  std::map<std::string, bool> decided;
};

struct PersonResult {
  nlohmann::ordered_json plan;       // no values: for the approvers
  nlohmann::ordered_json exported;   // the person's records, whole: for the person
  nlohmann::ordered_json ids;        // the plan's tokens for personal ids: kept only until the check passes
};

// Throws IrError when the rules contradict themselves (a regulated source to delete, an anonymise
// without fields) or no identity is given.
PersonResult build_person_request(const PersonInputs& in);

// After the erasure: the systems' exports again, checked against the plan. Every record to delete
// is gone, every anonymised one has its fields empty and no longer holds the identity, every kept
// one is still there, and nothing else holds the identity.
nlohmann::ordered_json verify_person_request(const nlohmann::ordered_json& plan, const PersonInputs& in,
                                             const nlohmann::ordered_json& ids = nlohmann::ordered_json::object());

std::string person_plan_markdown(const nlohmann::ordered_json& plan);
std::string person_verify_markdown(const nlohmann::ordered_json& check);

}  // namespace optum
