#pragma once
// optum app: Optum Audit as an app the person opens in their browser (docs: the Audit v1 plan). A
// server on 127.0.0.1 only, on a free port, with a token minted at start (given to the browser in the
// address's #fragment, which never leaves the computer; every API call carries it; a request whose
// Host isn't this server is refused, so another site can't reach it). The steps:
//   start    what Optum may read (browser history, installed apps), then optum detect
//   review   each tool found: include, skip or personal (remembered); add a tool by name
//   costs    card or bank statements (CSV), read here; only known vendors' charges are used, every
//            other merchant dropped (a statement holds all of a person's spending)
//   results  the report, the brief for their AI, and the applications log, saved in the data folder
// Everything is kept in the data folder (decisions, statements, reports): "forget everything" empties
// it. Nothing is sent anywhere.

#include <filesystem>
#include <string>
#include <vector>

namespace optum {

struct AppOptions {
  int port = 0;                                        // 0: any free port
  bool open_browser = true;
  std::filesystem::path data;                          // default: ~/.local/share/optum-audit, or %APPDATA%\Optum Audit
  std::filesystem::path catalog;                       // default: the catalog compiled in
  std::vector<std::filesystem::path> history_files;    // for tests: these instead of the usual places
  std::vector<std::filesystem::path> app_dirs;
  std::string as_of;                                   // for tests: YYYY-MM-DD
};

// Runs until stopped (Ctrl+C). Prints the address to open.
int run_app(const AppOptions& opt);

std::filesystem::path default_app_data();

}  // namespace optum
