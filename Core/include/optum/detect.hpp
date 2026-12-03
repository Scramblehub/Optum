#pragma once
// optum detect: the software a person uses, found on their own computer (docs/plans: Optum Audit v1,
// the Solo detection layer), so they don't have to remember it. Read locally, nothing sent anywhere:
//   browser history  Chrome, Chromium, Brave, Edge, Vivaldi (their History files) and Firefox
//                    (places.sqlite), in the usual places on Linux (including snap and Flatpak) and
//                    Windows. Each file is copied to a private temporary folder first (a running
//                    browser locks it), read, and the copy deleted. Only each visit's time, duration
//                    and host are used: the rest of the address is dropped as it's read, and a host
//                    that isn't a catalog vendor's is only counted, never kept.
//   installed apps   Linux: the .desktop entries' names; Windows: the installed programs' names
//                    (the registry's Uninstall keys). Matched to a vendor by its "apps" names in the
//                    catalog, or its own name as a whole word.
// A vendor's "app_hosts" in the catalog say where its product is used (app.hubspot.com); visits to
// its other domains are its website (docs, pricing, sign-up) and don't count as use: "visited its
// website 104 times, never signed in to the app". With no app_hosts, every visit counts as use.
// Each vendor found: its category and the audit's path for it (build, keep, consolidate), the visits,
// the days used, first and last seen, the time on it (Chromium browsers record a visit's duration;
// Firefox doesn't), its hosts and browsers, and the apps installed. And the sessions (visits a gap of
// more than 30 minutes apart start a new one), for the activity log.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace optum {

struct DetectInputs {
  nlohmann::json catalog;                              // Core/catalog/vendors.json
  bool browsers = true, apps = true;                   // which sources to read
  std::vector<std::filesystem::path> history_files;    // given files (History or places.sqlite) instead of the usual places
  std::vector<std::filesystem::path> app_dirs;         // given folders of .desktop files instead of the usual places
  std::string as_of;                                   // YYYY-MM-DD; default: today (UTC)
  int days = 90;                                       // how far back the history is read
};

nlohmann::ordered_json detect(const DetectInputs& in);
std::string detect_markdown(const nlohmann::ordered_json& report);

}  // namespace optum
