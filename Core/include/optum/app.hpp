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
// it. Beta usage data, only if the person says yes when first asked (docs: beta telemetry): the server
// builds each event (counts, and catalog tool names, never personal or billing data), the page relays it
// to the telemetry address, the one other place its content security policy lets it reach.

#include <filesystem>
#include <iosfwd>
#include <string>
#include <vector>

namespace optum {

struct AppOptions {
  int port = 0;                                        // 0: any free port
  bool open_browser = true;                            // false: neither a window nor the browser (tests)
  bool use_browser = false;                            // the browser even where a window is possible
  std::filesystem::path data;                          // default: ~/.local/share/optum-audit, or %APPDATA%\Optum Audit
  std::filesystem::path catalog;                       // default: the catalog compiled in
  std::vector<std::filesystem::path> history_files;    // for tests: these instead of the usual places
  std::vector<std::filesystem::path> app_dirs;
  std::string as_of;                                   // for tests: YYYY-MM-DD
  std::string version = OPTUM_AUDIT_VERSION;           // the app's version (Core/CMakeLists.txt), in usage data
  // Where beta usage data goes, if the person agrees; "" or "off": never asked, nothing sent.
  // Default: OPTUM_TELEMETRY_URL from the environment, else https://telemetry.optumssc.com/v1/events.
  std::string telemetry_url = "default";
  // Where the page looks for a newer version, if the person agrees; "" or "off": never asked.
  // Default: OPTUM_UPDATE_URL from the environment, else https://optumssc.com/downloads/latest.json.
  std::string update_url = "default";
};

// Runs until stopped (Ctrl+C). Prints the address to open.
int run_app(const AppOptions& opt);

// optum-audit mcp: the person's own AI, over MCP (stdio, JSON-RPC, one message a line). Two tools:
// list_tools (what was found, as counts) and propose_decision (a suggestion with a reason, shown in the app
// for the person to accept). It reads the app's data folder and writes only ai-proposals.json and
// ai-log.jsonl there: never a decision, never a scan. Runs until its input ends.
int run_audit_mcp(const AppOptions& opt, std::istream& in, std::ostream& out);

std::filesystem::path default_app_data();

}  // namespace optum
