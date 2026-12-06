#pragma once
// The app's Assistant: a conversation with the person's own AI, limited to Optum's tools. Provider-neutral:
// each provider turns its own output into the same events, and the page draws only those.
//
//   claude-code   the person's Claude Code (the claude CLI, signed in): run headless with no built-in tools
//                 and only Optum's MCP server; its stream-json output is parsed here.
//   openai        any OpenAI-compatible chat endpoint the person runs or chooses: on their computer or network
//                 (Ollama, LM Studio, llama.cpp, vLLM) or a service with their own key over https:// (OpenAI,
//                 Anthropic, Google Gemini, OpenRouter...). Optum runs the tool loop itself, with the same tools
//                 and permissions. Keys are kept in the data folder, by service, and never sent to the page.
//
// Events: {"k":"text","t":...} a piece of the reply · {"k":"thinking"} · {"k":"tool","id","name","input"} a tool
// called · {"k":"tool_result","id","error","t"} what it returned (shortened) · {"k":"done"} · {"k":"error","t"} ·
// {"k":"stopped"} · {"k":"start","conversation"} first, with the conversation's id.
// Each conversation is kept in the data folder (conversations/ID.json) after every reply: the person can read it
// again and carry it on after Optum restarts, until they delete it (or forget everything).
// The AI can only do what the tools allow: see counts, suggest. The person decides in the app.

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

// Optum's tools for an AI: the schemas allowed now, and running one (returns its text; throws to fail).
struct AssistantTools {
  std::function<nlohmann::json()> schemas;  // [{name, description, inputSchema}]
  std::function<std::string(const std::string& name, const nlohmann::json& args)> call;
};

// One line of `claude -p --output-format stream-json --include-partial-messages` as events. Notes the
// session id (for --resume) when the line carries one.
std::vector<nlohmann::json> claude_events(const nlohmann::json& line, std::string* session);

// A program on the PATH or in the folders installers use (an app started from a launcher often has a short
// PATH). Windows also tries .exe and .cmd. Empty when it isn't found.
std::filesystem::path find_program(const std::string& name);

// The models an OpenAI-compatible server offers (GET {base_url}/models), with the person's key when it has one.
// http:// or https:// (certificates checked against the system's). Throws with a plain reason.
nlohmann::json list_models(const std::string& base_url, const std::string& key = "");

// What a reply looks like without a model's <think>...</think> reasoning.
std::string strip_thinking(const std::string& text);

class Assistant {
 public:
  struct Options {
    std::filesystem::path data;                // the person's data folder: config files and logs go here
    std::vector<std::string> mcp_command;      // the Audit intake's server, for Claude Code
    AssistantTools tools;                      // for providers Optum runs the loop for
    std::string claude_program;                // "" to look for claude; tests set a stand-in
  };
  explicit Assistant(Options o);
  ~Assistant();

  // The providers, what each needs, and whether it's ready. settings: the person's saved choices.
  nlohmann::json providers(const nlohmann::json& settings) const;
  // Starts a reply; returns the run's id. conversation: "" for a new one (its id comes back in the events).
  std::string start(const nlohmann::json& settings, const std::string& provider, const std::string& conversation, const std::string& message);
  // Events after the first `after`, and whether the run has finished.
  nlohmann::json poll(const std::string& run, std::size_t after);
  bool stop(const std::string& run);

  // The saved conversations, newest first: id, title (its first message, shortened), provider, started,
  // updated, and how many turns.
  nlohmann::json conversations() const;
  // One saved conversation, to show again: id, title, provider, and its turns ({you, events}). Null if there's none.
  nlohmann::json conversation(const std::string& id) const;
  // Deletes a saved conversation. False when there's none, or it's answering now.
  bool forget(const std::string& id);

  // The person's key for a service (by its address's origin); "" forgets it. A key never goes over plain
  // http:// except to this computer. Throws with a plain reason.
  void set_key(const std::string& base_url, const std::string& key);
  bool has_key(const std::string& base_url) const;
  std::string key_for(const std::string& base_url) const;

  struct Run;
  struct Conversation;

 private:
  nlohmann::json keys() const;
  std::filesystem::path conversation_file(const std::string& id) const;
  void save(const Conversation& c) const;
  Options opt_;
  mutable std::mutex mu_;
  std::map<std::string, std::shared_ptr<Run>> runs_;
  std::map<std::string, std::shared_ptr<Conversation>> conversations_;
};

}  // namespace optum
