// A native window showing a page this program serves: the app as an application, not a browser tab.
#pragma once

#include <string>

namespace optum {

// Shows `url` in a window titled `title` until the person closes it, then returns true. Returns false at
// once, without a window, when this computer can't show one: no display, or no system web view (on Linux,
// WebKitGTK, loaded only if present, so the program still starts without it). The caller then opens the
// browser instead.
bool show_window(const std::string& url, const std::string& title, int width, int height);

}  // namespace optum
