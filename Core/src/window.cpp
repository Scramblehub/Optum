#include "optum/window.hpp"

#include <cstdlib>

#ifdef _WIN32
#include <exception>

#include "webview/webview.h"
#else
#include <dlfcn.h>
#endif

namespace optum {

#ifdef _WIN32

// Edge WebView2, through webview. Where the runtime is missing (rare: it comes with Windows 10 and 11),
// webview throws, and the browser is used instead.
bool show_window(const std::string& url, const std::string& title, int width, int height) {
  try {
    webview::webview w(false, nullptr);
    w.set_title(title);
    w.set_size(width, height, WEBVIEW_HINT_NONE);
    w.navigate(url);
    w.run();
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

#else

// WebKitGTK and GTK 3, opened at run time: no headers or link-time dependency, so the download still runs
// where they aren't installed (it opens the browser there). The few calls used, by their C signatures.
namespace {

using GtkInitCheck = int (*)(int*, char***);
using GtkWindowNew = void* (*)(int);
using GtkWindowSetTitle = void (*)(void*, const char*);
using GtkWindowSetDefaultSize = void (*)(void*, int, int);
using GtkWindowSetIconName = void (*)(void*, const char*);
using GtkContainerAdd = void (*)(void*, void*);
using GtkWidgetShowAll = void (*)(void*);
using GtkMain = void (*)();
using GtkMainQuit = void (*)();
using GSignalConnectData = unsigned long (*)(void*, const char*, void (*)(), void*, void*, int);
using WebViewNew = void* (*)();
using WebViewLoadUri = void (*)(void*, const char*);

GtkMainQuit quit_fn = nullptr;
void on_destroy(void*, void*) { quit_fn(); }

}  // namespace

bool show_window(const std::string& url, const std::string& title, int width, int height) {
  if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY")) return false;
  void* lib = nullptr;
  for (const char* name : {"libwebkit2gtk-4.1.so.0", "libwebkit2gtk-4.0.so.37"})
    if ((lib = ::dlopen(name, RTLD_NOW | RTLD_GLOBAL))) break;
  if (!lib) return false;
  auto sym = [&](const char* n) { return ::dlsym(lib, n); };  // GTK's calls come in with WebKitGTK
  auto init = reinterpret_cast<GtkInitCheck>(sym("gtk_init_check"));
  auto window_new = reinterpret_cast<GtkWindowNew>(sym("gtk_window_new"));
  auto set_title = reinterpret_cast<GtkWindowSetTitle>(sym("gtk_window_set_title"));
  auto set_size = reinterpret_cast<GtkWindowSetDefaultSize>(sym("gtk_window_set_default_size"));
  auto set_icon = reinterpret_cast<GtkWindowSetIconName>(sym("gtk_window_set_icon_name"));
  auto add = reinterpret_cast<GtkContainerAdd>(sym("gtk_container_add"));
  auto show_all = reinterpret_cast<GtkWidgetShowAll>(sym("gtk_widget_show_all"));
  auto main_loop = reinterpret_cast<GtkMain>(sym("gtk_main"));
  quit_fn = reinterpret_cast<GtkMainQuit>(sym("gtk_main_quit"));
  auto connect = reinterpret_cast<GSignalConnectData>(sym("g_signal_connect_data"));
  auto view_new = reinterpret_cast<WebViewNew>(sym("webkit_web_view_new"));
  auto load = reinterpret_cast<WebViewLoadUri>(sym("webkit_web_view_load_uri"));
  if (!init || !window_new || !set_title || !set_size || !add || !show_all || !main_loop || !quit_fn || !connect || !view_new || !load)
    return false;
  // WebKit's DMA-BUF renderer aborts the whole program on some graphics drivers ("Could not create GBM EGL
  // display"); the plain renderer works everywhere. A person's own setting wins.
  ::setenv("WEBKIT_DISABLE_DMABUF_RENDERER", "1", 0);
  if (!init(nullptr, nullptr)) return false;
  void* win = window_new(0);  // GTK_WINDOW_TOPLEVEL
  set_title(win, title.c_str());
  set_size(win, width, height);
  if (set_icon) set_icon(win, "optum-audit");  // the icon install.sh puts in the theme; nothing if it isn't there
  void* view = view_new();
  add(win, view);
  connect(win, "destroy", reinterpret_cast<void (*)()>(&on_destroy), nullptr, nullptr, 0);
  load(view, url.c_str());
  show_all(win);
  main_loop();
  return true;
}

#endif

}  // namespace optum
