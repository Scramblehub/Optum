#include <catch2/catch_test_macros.hpp>

#include "optum/assistant.hpp"

using namespace optum;
using nlohmann::json;

TEST_CASE("assistant: Claude Code's stream-json lines become the page's events") {
  std::string session;
  auto ev = claude_events({{"type", "system"}, {"subtype", "init"}, {"session_id", "s1"},
                           {"mcp_servers", json::array({{{"name", "optum-audit"}, {"status", "connected"}}, {{"name", "other"}, {"status", "failed"}}})}},
                          &session);
  CHECK(session == "s1");
  CHECK(ev.empty());  // another server failing isn't Optum's problem

  ev = claude_events({{"type", "system"}, {"subtype", "init"}, {"mcp_servers", json::array({{{"name", "optum-audit"}, {"status", "failed"}}})}}, nullptr);
  REQUIRE(ev.size() == 1);
  CHECK(ev[0]["k"] == "error");

  ev = claude_events({{"type", "stream_event"}, {"event", {{"type", "content_block_delta"}, {"delta", {{"type", "text_delta"}, {"text", "Hi"}}}}}}, nullptr);
  CHECK(ev == std::vector<json>{{{"k", "text"}, {"t", "Hi"}}});
  ev = claude_events({{"type", "stream_event"}, {"event", {{"type", "content_block_start"}, {"content_block", {{"type", "thinking"}}}}}}, nullptr);
  CHECK(ev == std::vector<json>{{{"k", "thinking"}}});
  // Thinking text itself is never passed on.
  ev = claude_events({{"type", "stream_event"}, {"event", {{"type", "content_block_delta"}, {"delta", {{"type", "thinking_delta"}, {"thinking", "secret"}}}}}}, nullptr);
  CHECK(ev.empty());

  ev = claude_events({{"type", "assistant"},
                      {"message", {{"content", json::array({{{"type", "text"}, {"text", "x"}},
                                                            {{"type", "tool_use"}, {"id", "t1"}, {"name", "mcp__optum-audit__propose_decision"},
                                                             {"input", {{"vendor", "Slack"}}}}})}}}},
                     nullptr);
  REQUIRE(ev.size() == 1);  // the text came already, as deltas
  CHECK(ev[0] == json({{"k", "tool"}, {"id", "t1"}, {"name", "propose_decision"}, {"input", {{"vendor", "Slack"}}}}));

  ev = claude_events({{"type", "user"},
                      {"message", {{"content", json::array({{{"type", "tool_result"}, {"tool_use_id", "t1"}, {"is_error", true},
                                                             {"content", json::array({{{"type", "text"}, {"text", "refused"}}})}}})}}}},
                     nullptr);
  REQUIRE(ev.size() == 1);
  CHECK(ev[0]["k"] == "tool_result");
  CHECK(ev[0]["id"] == "t1");
  CHECK(ev[0]["error"] == true);
  CHECK(ev[0]["t"] == "refused");

  CHECK(claude_events({{"type", "result"}, {"subtype", "success"}, {"is_error", false}}, nullptr) == std::vector<json>{{{"k", "done"}}});
  ev = claude_events({{"type", "result"}, {"subtype", "error_max_turns"}, {"is_error", true}}, nullptr);
  REQUIRE(ev.size() == 1);
  CHECK(ev[0]["k"] == "error");
  CHECK(claude_events("not an object", nullptr).empty());
}

TEST_CASE("assistant: a model's <think> reasoning is dropped from the reply") {
  CHECK(strip_thinking("<think>\nplan it\n</think>\n\nThe answer") == "The answer");
  CHECK(strip_thinking("a<think>x</think>b<think>y</think>c") == "abc");
  CHECK(strip_thinking("<think>never closed") == "");
  CHECK(strip_thinking("plain") == "plain");
}
