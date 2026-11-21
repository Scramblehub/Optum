#pragma once
// optum serve: the builder's suite as a web app. One server, two ways to reach it: run on your own
// machine and open http://127.0.0.1:<port> (the downloadable app), or put it behind a Cloudflare
// Tunnel (the web app; docs/serve.md). It always binds to 127.0.0.1: the tunnel connects locally,
// nothing listens on the network.
//
//   /login              Optum's own sign-in (users from a users file: optum users add)
//   /suite/             the suite's page, and its files (openapi.json, types.ts, suite.json, ...)
//   /mock/<path>        the mock back end, in memory: the learned lifecycles enforced (409 otherwise)
//   /api/...            me, version (hot reload), logout; admin: rebuild, reset-mock
//
// Hot reload: the recordings and the model (and with --dev-template the page template) are watched;
// on a change the suite is rebuilt, the mock reset to it, and open pages reload.

#include <filesystem>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>

namespace optum {

struct ServeOptions {
  std::filesystem::path model;          // optum model -f json
  std::filesystem::path recordings;     // recorded traffic
  std::filesystem::path users;          // the users file (optum users add)
  std::filesystem::path dev_template;   // a page template read from disk on every build; empty: compiled in
  int port = 8400;                      // 0: any free port
  bool secure_cookies = false;          // served over https (behind the tunnel): cookies marked Secure
  int session_hours = 12;
  std::function<void(const std::string&)> log;  // where to say what happens (sign-ins, rebuilds)
};

// Runs until the process is stopped. Refuses to start without an admin in the users file.
int serve(const ServeOptions& opt);

// The users file: names, roles (admin, viewer) and PBKDF2-SHA256 password hashes; written 0600.
void users_add(const std::filesystem::path& file, const std::string& name, const std::string& role, const std::string& password);
bool users_remove(const std::filesystem::path& file, const std::string& name);
nlohmann::ordered_json users_list(const std::filesystem::path& file);  // names and roles, never hashes

}  // namespace optum
