#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

#include "optum/audit.hpp"
#include "optum/mcp.hpp"

using namespace optum;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {
fs::path fresh(const char* name) {
  const fs::path p = fs::temp_directory_path() / (std::string("optum_mcp_") + name + ".jsonl");
  fs::remove(p);
  return p;
}
json call(int id) {
  return {{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"}, {"params", {{"name", "change"}, {"arguments", {{"n", id}}}}}};
}
}  // namespace

TEST_CASE("mcp: the intent is recorded before the call, the outcome after, under one op id", "[mcp]") {
  const fs::path log = fresh("ok");
  int ran = 0;
  McpServer s{"t", {{"change", "", {{"type", "object"}}, [&](const json&) { ++ran; return json("done"); }}}, log, "tester", "x"};
  const json r = mcp_handle(s, call(1));
  CHECK(ran == 1);
  CHECK_FALSE(r["result"].value("isError", false));
  CHECK(audit_verify(log).ok);
  std::ifstream f(log);
  std::string a, b;
  std::getline(f, a);
  std::getline(f, b);
  const json intent = json::parse(a), outcome = json::parse(b);
  CHECK(intent["action"] == "mcp t change (started)");
  CHECK(intent["detail"]["arguments"]["n"] == 1);
  CHECK(outcome["action"] == "mcp t change");
  CHECK(outcome["detail"]["op"] == intent["hash"].get<std::string>().substr(0, 16));
  CHECK(mcp_unfinished(log).empty());
}

TEST_CASE("mcp: if the intent can't be recorded, the call doesn't run", "[mcp]") {
  const fs::path log = fresh("broken");
  audit_append(log, "a", "x", "y", json::object());
  { std::ofstream(log, std::ios::app) << "{\"seq\": 9, \"tampered\": true}\n"; }
  int ran = 0;
  McpServer s{"t", {{"change", "", {{"type", "object"}}, [&](const json&) { ++ran; return json("done"); }}}, log, "tester", "x"};
  CHECK_THROWS(mcp_handle(s, call(1)));
  CHECK(ran == 0);
}

TEST_CASE("mcp: if the outcome can't be recorded, the caller is told the call ran, and it's listed unfinished", "[mcp]") {
  const fs::path log = fresh("outcome");
  int ran = 0;
  // The call runs, and the chain is broken before its outcome can be written.
  McpServer s{"t",
              {{"change", "", {{"type", "object"}}, [&](const json&) {
                  ++ran;
                  std::ofstream(log, std::ios::app) << "{\"seq\": 9, \"tampered\": true}\n";
                  return json("done");
                }}},
              log, "tester", "x"};
  const json r = mcp_handle(s, call(7));
  CHECK(ran == 1);
  REQUIRE(r.contains("error"));
  const std::string msg = r["error"]["message"].get<std::string>();
  const auto un = mcp_unfinished(log);
  REQUIRE(un.size() == 1);
  CHECK(msg.find("operation " + un[0]["op"].get<std::string>() + " ran") != std::string::npos);
  CHECK(msg.find("don't retry") != std::string::npos);
  CHECK(un[0]["arguments"]["n"] == 7);
}
