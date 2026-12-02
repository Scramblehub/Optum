#pragma once
// optum check-requests: request-side contract checks (docs/notes/saas-profiles/stripe.md, "API drift
// found"). A vendor's new API version can stop accepting a parameter the company sends (Stripe's
// payment_method_types on payment intents) while its responses look the same, so the response
// contract check doesn't see it, and it shows as a 400 at write time. This checks, offline, the
// requests the company was recorded sending (optum infer's learned spec: each operation's body
// fields and query keys) against the vendor's published description of the version to move to
// (OpenAPI 3, JSON):
//   gone              an operation the company calls that the version no longer has
//   not_accepted      a body field or query key it sends that the operation doesn't take
//   newly_required    a parameter the operation requires that the company never sends
// An operation whose body takes any field (additionalProperties, or no properties described) isn't
// judged on its fields. Replaying recorded requests against the version in the vendor's test mode is
// the stronger check; this one needs no access and writes nothing.

#include <nlohmann/json.hpp>
#include <string>

namespace optum {

struct RequestCheckInputs {
  nlohmann::json spec;     // optum infer's <tool>.spec.json
  nlohmann::json openapi;  // the vendor's OpenAPI 3 description of the version to check against
  std::string tool;        // for the report's title
};

// {"tool", "version", "operations": [{operation, calls, status: ok|gone|changed|not judged, not_accepted,
//  newly_required, matched}], "passed"}
nlohmann::ordered_json check_requests(const RequestCheckInputs& in);
std::string check_requests_markdown(const nlohmann::ordered_json& report);

}  // namespace optum
