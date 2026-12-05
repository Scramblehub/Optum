// optum-audit: Optum Audit, the app people download. Starting it opens its window (or the browser) at the audit,
// served by this computer only (optum/app.hpp). The same as `optum app`, without the rest of optum.
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iostream>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "optum/app.hpp"
#include "optum/ir.hpp"

namespace {

const char* kHelp =
    "Optum Audit: find the software you pay for, choose what counts, and get your report.\n"
    "\n"
    "Usage: optum-audit [--port N] [--browser] [--no-open] [--data FOLDER]\n"
    "       optum-audit mcp [--data FOLDER]    for your own AI (an MCP server on stdio)\n"
    "\n"
    "Starting it opens its window (or your browser, where there's no system web view) at a page this\n"
    "computer serves (127.0.0.1 only). It reads your\n"
    "browser history and installed apps here, asks which tools to include, and makes your report, the\n"
    "brief for your AI and the applications log. Your history, statements and reports stay on this computer;\n"
    "anonymous usage data is sent only if you agree when first asked (beta). Close the window to stop it.\n"
    "\n"
    "  --port N        listen on port N (default: any free port)\n"
    "  --browser       use your browser instead of its own window\n"
    "  --no-open       open neither; print the address instead\n"
    "  --data FOLDER   keep your choices, statements and reports here (default: your user data folder)\n"
    "  --version       print the version\n";

}  // namespace

int main(int argc, char** argv) {
  optum::AppOptions opt;
  opt.version = OPTUM_AUDIT_VERSION;
  bool mcp = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (i == 1 && a == "mcp") {
      mcp = true;
      continue;
    }
    auto value = [&](const char* name) -> std::string {
      if (i + 1 >= argc) {
        std::cerr << "optum-audit: " << name << " needs a value\n";
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "-h" || a == "--help") {
      std::cout << kHelp;
      return 0;
    } else if (a == "--version") {
      std::cout << "optum-audit " << OPTUM_AUDIT_VERSION << "\n";
      return 0;
    } else if (a == "--browser") {
      opt.use_browser = true;
    } else if (a == "--no-open") {
      opt.open_browser = false;
    } else if (a == "--port") {
      opt.port = std::atoi(value("--port").c_str());
    } else if (a == "--data") {
      opt.data = value("--data");
    } else if (a == "--test-history") {  // tests only: sample files instead of the usual places
      opt.history_files.push_back(value("--test-history"));
    } else if (a == "--test-apps-dir") {
      opt.app_dirs.push_back(value("--test-apps-dir"));
    } else if (a == "--test-as-of") {
      opt.as_of = value("--test-as-of");
    } else {
      std::cerr << "optum-audit: unknown option " << a << " (see --help)\n";
      return 2;
    }
  }
  try {
    if (mcp) return optum::run_audit_mcp(opt, std::cin, std::cout);
    return optum::run_app(opt);
  } catch (const std::exception& e) {
    std::cerr << "optum-audit: " << e.what() << "\n";
#ifdef _WIN32
    // A windowed program: started by a double-click there's no console to read it in, so a message box.
    if (!GetStdHandle(STD_ERROR_HANDLE)) {
      const std::string text = std::string("Optum Audit couldn't start:\n\n") + e.what();
      MessageBoxA(nullptr, text.c_str(), "Optum Audit", MB_OK | MB_ICONERROR);
    }
#endif
    return 1;
  }
}
