#include <catch2/catch_test_macros.hpp>

#include "optum/infer.hpp"

using namespace optum;
using nlohmann::json;

TEST_CASE("infer: ids in paths fold, names don't", "[infer]") {
  CHECK(template_path("/wp-json/wc/v3/orders/2026") == "/wp-json/wc/v3/orders/{}");
  CHECK(template_path("/v1/charges/ch_Rk0oMioJB0GZRVq/refund") == "/v1/charges/{}/refund");
  CHECK(template_path("/jobs/3fa85f64-5717-4562-b3fc-2c963f66afa6") == "/jobs/{}");
  CHECK(template_path("/items/507f1f77bcf86cd799439011") == "/items/{}");  // 24 hex digits
  CHECK(template_path("/webhook/abandoned-cart") == "/webhook/abandoned-cart");
  CHECK(template_path("/api/v2/users") == "/api/v2/users");
  CHECK(template_path("/x_short/deadbeef") == "/x_short/deadbeef");  // a word, not an id
  CHECK(template_path("") == "");
  // Generated tokens: 12+ letters and digits with the digits in two or more runs (a spreadsheet's
  // document id, an Airtable-style table id); names a person gives keep one run at most.
  CHECK(template_path("/api/docs/eEKiDdnBVq1Py86C9rt6RP/tables/VIPs/records") == "/api/docs/{}/tables/VIPs/records");
  CHECK(template_path("/api/v2/tables/m1ju4n2rkc1d656/records") == "/api/v2/tables/{}/records");
  CHECK(template_path("/reports/orders2024/summary") == "/reports/orders2024/summary");
  CHECK(template_path("/api/v2/subscriptionPlans") == "/api/v2/subscriptionPlans");
}

TEST_CASE("infer: a generic collection word takes the resource's name from before it", "[infer]") {
  CHECK(resource_name("/api/docs/{}/tables/VIPs/records") == "VIPs");
  CHECK(resource_name("/api/v2/tables/{}/records") == "records");  // after an id, the word stays
  CHECK(resource_name("/wp-json/wc/v3/orders/{}") == "orders");
  CHECK(resource_name("/api/v1/Contact") == "Contact");
}

TEST_CASE("infer: a JSON-RPC create is an operation on its model, with the record's fields", "[infer]") {
  const json rec = {{"tool", "accounting"}, {"started", "2026-11-20T10:00:00Z"}, {"method", "POST"}, {"path", "/jsonrpc"},
                    {"client", "owned"},
                    {"request", {{"body", {{"params", {{"service", "object"}, {"method", "execute_kw"},
                                 {"args", {"db", 2, "x", "account.move", "create", {{{"ref", "order 1"}, {"partner_id", 7}}}}}}}}}}},
                    {"response", {{"status", 200}, {"body", {{"result", 5}}}}}};
  const auto spec = learn_spec({rec});
  REQUIRE(spec["operations"].contains("rpc account.move.create"));
  const auto& op = spec["operations"]["rpc account.move.create"];
  CHECK(op["clients"]["owned"] == 1);
  CHECK(op["request_fields"].contains("ref"));
  CHECK(op["resource"] == "account.move");
  CHECK(spec["resources"]["account.move"].contains("partner_id"));
}

TEST_CASE("infer: a status sent or returned over time is a status change", "[infer]") {
  auto put = [](const char* t, const char* status) {
    return json{{"tool", "shop"}, {"started", t}, {"method", "PUT"}, {"path", "/orders/9"}, {"client", "hooks"},
                {"request", {{"body", {{"status", status}}}}}, {"response", {{"status", 200}, {"body", {{"id", 9}, {"status", status}}}}}};
  };
  // Out of order on purpose: changes follow time, not file order.
  const auto spec = learn_spec({put("2026-11-20T10:02:00Z", "completed"), put("2026-11-20T10:01:00Z", "processing"),
                                put("2026-11-20T10:01:30Z", "processing")});
  CHECK(spec["status_changes"]["orders"] == nlohmann::ordered_json{{"processing -> completed", 1}});
  CHECK(spec["operations"]["PUT /orders/{}"]["calls"] == 3);
}

namespace {
json call(const char* t, const char* method, const char* path, json body, json resp) {
  return json{{"tool", "stripe"}, {"started", t}, {"method", method}, {"path", path}, {"client", "app"},
              {"request", {{"body", std::move(body)}}}, {"response", {{"status", 200}, {"body", std::move(resp)}}}};
}
}  // namespace

TEST_CASE("infer: /x/{id}/verb answering with that same record is an action on x; a new record is a sub-collection", "[infer]") {
  const auto spec = learn_spec({
      call("2026-11-20T10:00:00Z", "POST", "/v1/invoices", {{"customer", "cus_VgBNrKYQFwtvu9"}}, {{"id", "in_1Uep0RGiwCJhuQSTN6wne7G9"}, {"status", "draft"}}),
      call("2026-11-20T10:01:00Z", "POST", "/v1/invoices/in_1Uep0RGiwCJhuQSTN6wne7G9/finalize", nullptr, {{"id", "in_1Uep0RGiwCJhuQSTN6wne7G9"}, {"status", "open"}}),
      call("2026-11-20T10:02:00Z", "POST", "/v1/invoices/in_1Uep0RGiwCJhuQSTN6wne7G9/pay", nullptr, {{"id", "in_1Uep0RGiwCJhuQSTN6wne7G9"}, {"status", "paid"}}),
      call("2026-11-20T10:03:00Z", "POST", "/v1/customers/cus_VgBNrKYQFwtvu9/balance_transactions", {{"amount", -500}}, {{"id", "cbtxn_1UepAbGiwCJhuQSTq0k3Lmn8"}, {"amount", -500}}),
  });
  CHECK(spec["operations"]["POST /v1/invoices/{}/pay"]["resource"] == "invoices");
  CHECK(spec["operations"]["POST /v1/invoices/{}/pay"]["action"] == "pay");
  CHECK(spec["operations"]["POST /v1/customers/{}/balance_transactions"]["resource"] == "balance_transactions");
  CHECK_FALSE(spec["operations"]["POST /v1/customers/{}/balance_transactions"].contains("action"));
  // The actions' answers are the invoice's: its lifecycle, from the statuses returned.
  CHECK(spec["status_changes"]["invoices"] == nlohmann::ordered_json{{"draft -> open", 1}, {"open -> paid", 1}});
  CHECK(spec["statuses_seen"]["invoices"] == nlohmann::ordered_json{{"draft", 1}, {"open", 1}, {"paid", 1}});
}

TEST_CASE("infer: an id with a format extension is templated; the extension isn't part of the resource", "[infer]") {
  CHECK(template_path("/admin/api/2025-10/orders/1023.json") == "/admin/api/2025-10/orders/{}.json");
  CHECK(template_path("/admin/api/2025-10/orders.json") == "/admin/api/2025-10/orders.json");
  CHECK(resource_name("/admin/api/2025-10/orders/{}.json") == "orders");
  CHECK(resource_name("/admin/api/2025-10/orders.json") == "orders");
  CHECK(template_path("/files/report.json") == "/files/report.json");  // a name, not an id
}

TEST_CASE("infer: lifecycles from any field named so: state, stage, fields.Status, order_status, numeric codes", "[infer]") {
  auto patch = [](const char* t, const char* path, json body, json resp) {
    return json{{"tool", "crm"}, {"started", t}, {"method", "PATCH"}, {"path", path}, {"client", "app"},
                {"request", {{"body", body}}}, {"response", {{"status", 200}, {"body", resp}}}};
  };
  const auto spec = learn_spec({
      patch("2026-11-20T10:00:00Z", "/deals/1", {{"dealstage", "qualified"}}, {{"id", 1}, {"dealstage", "qualified"}}),
      patch("2026-11-20T10:01:00Z", "/deals/1", {{"dealstage", "won"}}, {{"id", 1}, {"dealstage", "won"}}),
      patch("2026-11-20T10:02:00Z", "/rows/7", {{"fields", {{"Status", "Done"}}}}, {{"id", 7}, {"fields", {{"Status", "Done"}}}}),
      patch("2026-11-20T10:03:00Z", "/moves/3", {{"state", "posted"}}, json::object()),  // no id in the answer: the path's
      patch("2026-11-20T10:04:00Z", "/codes/5", {{"status", 3}}, {{"id", 5}, {"status", 3}}),
  });
  CHECK(spec["status_changes"]["deals.dealstage"] == nlohmann::ordered_json{{"qualified -> won", 1}});
  CHECK(spec["statuses_seen"]["rows.fields.Status"] == nlohmann::ordered_json{{"Done", 1}});
  CHECK(spec["statuses_seen"]["moves.state"] == nlohmann::ordered_json{{"posted", 1}});
  CHECK(spec["statuses_seen"]["codes"] == nlohmann::ordered_json{{"3", 1}});
  CHECK(lifecycle_fields(json{{"status_code", 200}, {"statuses", json::array()}}).empty());  // not lifecycles
}

namespace {
json gql(const char* t, const char* query, json variables, json data, json errors = nullptr) {
  json resp = {{"data", std::move(data)}};
  if (!errors.is_null()) resp["errors"] = std::move(errors);
  return json{{"tool", "shopify"}, {"started", t}, {"method", "POST"}, {"path", "/admin/api/2026-01/graphql.json"}, {"client", "app"},
              {"request", {{"body", {{"query", query}, {"variables", std::move(variables)}}}}},
              {"response", {{"status", 200}, {"body", std::move(resp)}}}};
}
}  // namespace

TEST_CASE("infer: GraphQL: each top-level field is an operation; aliases and fragments read right", "[infer]") {
  const auto spec = learn_spec({
      gql("2026-11-20T10:00:00Z", "mutation two($a: P!, $b: P!) { first: productCreate(product: $a) { product { id status } } "
                                  "second: productCreate(product: $b) { product { id status } } }",
          json::object(), {{"first", {{"product", {{"id", "gid://shopify/Product/1"}, {"status", "ACTIVE"}}}}},
                           {"second", {{"product", {{"id", "gid://shopify/Product/2"}, {"status", "DRAFT"}}}}}}),
      gql("2026-11-20T10:01:00Z", "query both { shop { name } products(first: 5) { nodes { ...P } } } fragment P on Product { id status }",
          json::object(), {{"shop", {{"name", "x"}}}, {"products", {{"nodes", json::array()}}}}),
  });
  CHECK(spec["operations"]["mutation productCreate"]["calls"] == 2);
  CHECK(spec["operations"]["mutation productCreate"]["resource"] == "Product");
  CHECK(spec["operations"].contains("query shop"));
  CHECK(spec["operations"]["query products"]["resource"] == "Product");
  CHECK(spec["statuses_seen"]["Product"] == nlohmann::ordered_json{{"ACTIVE", 1}, {"DRAFT", 1}});
}

TEST_CASE("infer: GraphQL: the record a mutation acts on, by its best evidence; refusals inside a 200", "[infer]") {
  const auto spec = learn_spec({
      // The answer names the refund after the mutation, though the order comes first.
      gql("2026-11-20T10:00:00Z", "mutation refundCreate($input: RefundInput!) { refundCreate(input: $input) { order { id } refund { id } } }",
          {{"input", {{"orderId", "gid://shopify/Order/9"}}}},
          {{"refundCreate", {{"order", {{"id", "gid://shopify/Order/9"}}}, {"refund", {{"id", "gid://shopify/Refund/3"}}}}}}),
      // A background job answers; the order is the one the call names.
      gql("2026-11-20T10:01:00Z", "mutation orderCancel($orderId: ID!) { orderCancel(orderId: $orderId) { job { id } } }",
          {{"orderId", "gid://shopify/Order/9"}}, {{"orderCancel", {{"job", {{"id", "gid://shopify/Job/5"}}}}}}),
      // Refused first (no evidence), then answered: the later call corrects the type.
      gql("2026-11-20T10:02:00Z", "mutation orderMarkAsPaid($input: I!) { orderMarkAsPaid(input: $input) { order { id displayFinancialStatus } } }",
          json::object(), {{"orderMarkAsPaid", nullptr}}),
      gql("2026-11-20T10:03:00Z", "mutation orderMarkAsPaid($input: I!) { orderMarkAsPaid(input: $input) { order { id displayFinancialStatus } } }",
          json::object(), {{"orderMarkAsPaid", {{"order", {{"id", "gid://shopify/Order/9"}, {"displayFinancialStatus", "PAID"}}}}}}),
      // Always refused, inside an HTTP 200.
      gql("2026-11-20T10:04:00Z", "mutation customerCreate($input: C!) { customerCreate(input: $input) { customer { id } } }", json::object(),
          {{"customerCreate", nullptr}},
          json::array({{{"message", "not approved"}, {"path", {"customerCreate", "customer"}}, {"extensions", {{"code", "ACCESS_DENIED"}}}}})),
  });
  CHECK(spec["operations"]["mutation refundCreate"]["resource"] == "Refund");
  CHECK(spec["operations"]["mutation orderCancel"]["resource"] == "Order");
  CHECK(spec["operations"]["mutation orderMarkAsPaid"]["resource"] == "Order");
  CHECK(spec["statuses_seen"]["Order.displayFinancialStatus"] == nlohmann::ordered_json{{"PAID", 1}});
  CHECK(spec["operations"]["mutation customerCreate"]["errors"]["ACCESS_DENIED"] == 1);
  CHECK(spec["operations"]["mutation customerCreate"]["always_refused"] == true);
  CHECK(spec["operations"]["mutation customerCreate"]["resource"] == "Customer");
}
