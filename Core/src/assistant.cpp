#include "optum/assistant.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>

#include "optum/text.hpp"

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#endif
#include <httplib.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace optum {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

const char* const kSystemPrompt =
    "You are the person's assistant inside Optum, an app on their computer that finds the software they pay for and "
    "what they use of it. You can only use Optum's tools. list_tools shows the business tools Optum found, with what it "
    "saw as counts (visits, days, last use), never the person's browsing history. propose_decision suggests include, "
    "skip (exclude) or personal for one tool, with a reason the person reads; suggestions wait for them to accept them "
    "in Optum's Audit. You cannot read files, run commands or browse the web. A tool may be switched off by the person: "
    "if one is refused, say so. Answer briefly, in plain words.";

const char* const kMcpPrefix = "mcp__optum-audit__";

std::string new_id() {
  static std::mt19937_64 rng{std::random_device{}()};
  static std::mutex m;
  std::lock_guard<std::mutex> l(m);
  char b[17];
  std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(rng()));
  return b;
}

std::string shorten(const std::string& s, std::size_t n = 400) { return s.size() <= n ? s : s.substr(0, n) + "…"; }

std::string tool_name(const std::string& n) { return n.rfind(kMcpPrefix, 0) == 0 ? n.substr(std::string(kMcpPrefix).size()) : n; }

void write_text(const fs::path& p, const std::string& text) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f << text;
}

std::string read_tail(const fs::path& p, std::size_t n = 600) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  std::string s = ss.str();
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
  return s.size() <= n ? s : "…" + s.substr(s.size() - n);
}

// ---------------------------------------------------------------------------- a child process, streamed

#ifdef _WIN32

std::wstring wide(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

// One argument, quoted the way CommandLineToArgvW reads it back.
std::wstring quote_arg(const std::wstring& a) {
  if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
  std::wstring q = L"\"";
  for (std::size_t i = 0;; ++i) {
    std::size_t bs = 0;
    while (i < a.size() && a[i] == L'\\') {
      ++i;
      ++bs;
    }
    if (i == a.size()) {
      q.append(bs * 2, L'\\');
      break;
    }
    if (a[i] == L'"') {
      q.append(bs * 2 + 1, L'\\');
      q.push_back(L'"');
    } else {
      q.append(bs, L'\\');
      q.push_back(a[i]);
    }
  }
  q.push_back(L'"');
  return q;
}

#endif

// Runs argv[0] (a full path) in cwd with `input` on its stdin; each line of its stdout goes to on_line as
// it comes; stderr goes to err_file. *handle holds the process (a pid, or a HANDLE) while it runs, so
// another thread can stop it. Returns the exit code (-1 if it couldn't start or was stopped).
int stream_process(const std::vector<std::string>& argv, const std::string& input, const fs::path& cwd, const fs::path& err_file,
                   const std::function<void(const std::string&)>& on_line, std::atomic<long long>* handle) {
  std::string pending;
  auto feed = [&](const char* p, std::size_t n) {
    pending.append(p, n);
    std::size_t at;
    while ((at = pending.find('\n')) != std::string::npos) {
      std::string line = pending.substr(0, at);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      pending.erase(0, at + 1);
      if (!line.empty()) on_line(line);
    }
  };
#ifdef _WIN32
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE in_r = nullptr, in_w = nullptr, out_r = nullptr, out_w = nullptr;
  if (!CreatePipe(&in_r, &in_w, &sa, 0)) return -1;
  if (!CreatePipe(&out_r, &out_w, &sa, 0)) {
    CloseHandle(in_r);
    CloseHandle(in_w);
    return -1;
  }
  SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
  HANDLE err = CreateFileW(err_file.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  std::wstring line;
  for (const auto& a : argv) line += (line.empty() ? L"" : L" ") + quote_arg(wide(a));
  // A .cmd (npm's shims) runs through cmd.exe; anything else directly.
  const std::string first = argv.empty() ? "" : argv[0];
  const bool script = first.size() > 4 && (first.substr(first.size() - 4) == ".cmd" || first.substr(first.size() - 4) == ".bat");
  if (script) line = L"cmd.exe /d /s /c \"" + line + L"\"";
  STARTUPINFOW si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = in_r;
  si.hStdOutput = out_w;
  si.hStdError = err != INVALID_HANDLE_VALUE ? err : out_w;
  PROCESS_INFORMATION pi{};
  const std::wstring dir = cwd.wstring();
  const BOOL ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, dir.empty() ? nullptr : dir.c_str(), &si, &pi);
  CloseHandle(in_r);
  CloseHandle(out_w);
  if (err != INVALID_HANDLE_VALUE) CloseHandle(err);
  if (!ok) {
    CloseHandle(in_w);
    CloseHandle(out_r);
    return -1;
  }
  handle->store(reinterpret_cast<long long>(pi.hProcess));
  DWORD wrote = 0;
  if (!input.empty()) WriteFile(in_w, input.data(), static_cast<DWORD>(input.size()), &wrote, nullptr);
  CloseHandle(in_w);
  char buf[8192];
  DWORD got = 0;
  while (ReadFile(out_r, buf, sizeof buf, &got, nullptr) && got > 0) feed(buf, got);
  CloseHandle(out_r);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  handle->store(-1);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return static_cast<int>(code);
#else
  static std::once_flag no_sigpipe;
  std::call_once(no_sigpipe, [] { ::signal(SIGPIPE, SIG_IGN); });  // a child that exits early mustn't take the app with it
  int in[2], out[2];
  if (::pipe2(in, O_CLOEXEC) != 0) return -1;
  if (::pipe2(out, O_CLOEXEC) != 0) {
    ::close(in[0]);
    ::close(in[1]);
    return -1;
  }
  std::vector<char*> args;
  for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
  args.push_back(nullptr);
  const std::string err_path = err_file.string(), dir = cwd.string();
  const pid_t pid = ::fork();
  if (pid == 0) {  // the child: only async-signal-safe calls until exec
    ::setpgid(0, 0);  // its own group, so stopping it stops what it started too
    ::dup2(in[0], 0);
    ::dup2(out[1], 1);
    const int e = ::open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (e >= 0) ::dup2(e, 2);
    if (!dir.empty() && ::chdir(dir.c_str()) != 0) ::_exit(126);
    ::execv(args[0], args.data());
    ::_exit(127);
  }
  ::close(in[0]);
  ::close(out[1]);
  if (pid < 0) {
    ::close(in[1]);
    ::close(out[0]);
    return -1;
  }
  handle->store(pid);
  for (std::size_t off = 0; off < input.size();) {
    const ssize_t w = ::write(in[1], input.data() + off, input.size() - off);
    if (w <= 0) break;
    off += static_cast<std::size_t>(w);
  }
  ::close(in[1]);
  char buf[8192];
  for (;;) {
    const ssize_t r = ::read(out[0], buf, sizeof buf);
    if (r > 0) feed(buf, static_cast<std::size_t>(r));
    else if (r < 0 && errno == EINTR) continue;
    else break;
  }
  ::close(out[0]);
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  handle->store(-1);
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

void kill_process(long long h) {
  if (h < 0) return;
#ifdef _WIN32
  TerminateProcess(reinterpret_cast<HANDLE>(h), 1);
#else
  ::kill(-static_cast<pid_t>(h), SIGTERM);
#endif
}

// An http:// or https:// address as its origin (scheme, host, port: what httplib connects to) and its path.
bool split_url(const std::string& url, std::string* origin, std::string* path) {
  const std::size_t start = url.rfind("https://", 0) == 0 ? 8 : url.rfind("http://", 0) == 0 ? 7 : 0;
  if (!start) return false;
  const std::size_t slash = url.find('/', start);
  *origin = url.substr(0, slash);
  *path = slash == std::string::npos ? "" : url.substr(slash);
  while (!path->empty() && path->back() == '/') path->pop_back();
  return origin->size() > start && origin->find_first_of(" \t\r\n@?#") == std::string::npos;
}

// Is the address's host this computer? A key may travel over plain http:// only there.
bool loopback(const std::string& origin) {
  std::string h = origin.substr(origin.find("://") + 3);
  if (!h.empty() && h[0] == '[') h = h.substr(1, h.find(']') - 1);
  else h = h.substr(0, h.find(':'));
  return h == "localhost" || h == "::1" || h.rfind("127.", 0) == 0;
}

// The headers a service wants for its key. Anthropic's compatible API takes the usual Bearer key for chat, and its
// own header for listing models.
httplib::Headers key_headers(const std::string& origin, const std::string& key) {
  httplib::Headers h;
  if (key.empty()) return h;
  h.emplace("Authorization", "Bearer " + key);
  if (origin == "https://api.anthropic.com") {
    h.emplace("x-api-key", key);
    h.emplace("anthropic-version", "2023-06-01");
  }
  return h;
}

// What a service said, without the key in it (some echo part of a wrong one back).
std::string redact(std::string text, const std::string& key) {
  if (key.size() >= 8)
    for (std::size_t at; (at = text.find(key)) != std::string::npos;) text.replace(at, key.size(), "[your key]");
  return text;
}

std::string why_unreachable(const std::string& url, httplib::Error e) {
  if (e == httplib::Error::SSLServerVerification || e == httplib::Error::SSLServerHostnameVerification)
    return "couldn't check " + url + "'s certificate, so Optum didn't send anything (" + httplib::to_string(e) + ")";
  return "couldn't reach " + url + " (" + httplib::to_string(e) + ")";
}

// Services with an OpenAI-compatible API, offered as presets. Any other address works too.
json services() {
  return json::array({
      {{"id", "local"}, {"name", "On this computer or your network"}, {"base_url", "http://127.0.0.1:11434/v1"}, {"key", false},
       {"hint", "Ollama: http://127.0.0.1:11434/v1 · LM Studio: http://127.0.0.1:1234/v1 · llama.cpp: http://127.0.0.1:8080/v1"}},
      {{"id", "openai"}, {"name", "OpenAI"}, {"base_url", "https://api.openai.com/v1"}, {"key", true}, {"hint", "A key from platform.openai.com"}},
      {{"id", "anthropic"}, {"name", "Anthropic"}, {"base_url", "https://api.anthropic.com/v1"}, {"key", true}, {"hint", "A key from console.anthropic.com"}},
      {{"id", "gemini"}, {"name", "Google Gemini"}, {"base_url", "https://generativelanguage.googleapis.com/v1beta/openai"}, {"key", true},
       {"hint", "A key from aistudio.google.com"}},
      {{"id", "openrouter"}, {"name", "OpenRouter"}, {"base_url", "https://openrouter.ai/api/v1"}, {"key", true},
       {"hint", "A key from openrouter.ai: many companies' models through one key"}},
      {{"id", "other"}, {"name", "Another address"}, {"base_url", ""}, {"key", false}, {"hint", "Any server with an OpenAI-compatible API"}},
  });
}

}  // namespace

// ---------------------------------------------------------------------------- pure helpers

std::vector<json> claude_events(const json& line, std::string* session) {
  std::vector<json> out;
  if (!line.is_object()) return out;
  if (session && line.contains("session_id") && line["session_id"].is_string()) *session = line["session_id"].get<std::string>();
  const std::string type = line.value("type", "");
  if (type == "system" && line.value("subtype", "") == "init") {
    for (const auto& s : line.value("mcp_servers", json::array()))
      if (s.value("name", "") == "optum-audit" && s.value("status", "") == "failed")
        out.push_back({{"k", "error"}, {"t", "Optum's tools didn't connect to Claude Code (" + s.value("status", "?") + ")."}});
  } else if (type == "stream_event") {
    const json& ev = line.value("event", json::object());
    const std::string et = ev.value("type", "");
    if (et == "content_block_start" && ev.value("content_block", json::object()).value("type", "") == "thinking") out.push_back({{"k", "thinking"}});
    if (et == "content_block_delta") {
      const json& d = ev.value("delta", json::object());
      if (d.value("type", "") == "text_delta" && !d.value("text", "").empty()) out.push_back({{"k", "text"}, {"t", d.value("text", "")}});
    }
  } else if (type == "assistant") {
    for (const auto& c : line.value("message", json::object()).value("content", json::array()))
      if (c.value("type", "") == "tool_use")
        out.push_back({{"k", "tool"}, {"id", c.value("id", "")}, {"name", tool_name(c.value("name", ""))}, {"input", c.value("input", json::object())}});
  } else if (type == "user") {
    const json& content = line.value("message", json::object()).value("content", json());
    if (content.is_array())
      for (const auto& c : content) {
        if (c.value("type", "") != "tool_result") continue;
        std::string text;
        const json& r = c.value("content", json());
        if (r.is_string()) text = r.get<std::string>();
        else if (r.is_array())
          for (const auto& p : r)
            if (p.value("type", "") == "text") text += p.value("text", "");
        out.push_back({{"k", "tool_result"}, {"id", c.value("tool_use_id", "")}, {"error", c.value("is_error", false)}, {"t", shorten(text)}});
      }
  } else if (type == "result") {
    if (line.value("is_error", false) || line.value("subtype", "") != "success")
      out.push_back({{"k", "error"}, {"t", line.value("result", json()).is_string() ? line["result"].get<std::string>() : "Claude Code stopped: " + line.value("subtype", "an error")}});
    else
      out.push_back({{"k", "done"}});
  }
  return out;
}

std::string strip_thinking(const std::string& text) {
  std::string s = text;
  for (std::size_t a; (a = s.find("<think>")) != std::string::npos;) {
    const std::size_t b = s.find("</think>", a);
    s.erase(a, b == std::string::npos ? std::string::npos : b + 8 - a);
  }
  const std::size_t first = s.find_first_not_of(" \t\r\n");
  return first == std::string::npos ? "" : s.substr(first);
}

fs::path find_program(const std::string& name) {
  std::vector<fs::path> dirs;
  const char* path = std::getenv("PATH");
#ifdef _WIN32
  const char sep = ';';
  const std::vector<std::string> names = {name + ".exe", name + ".cmd", name};
#else
  const char sep = ':';
  const std::vector<std::string> names = {name};
#endif
  if (path)
    for (std::string p(path), d; !p.empty();) {
      const std::size_t at = p.find(sep);
      d = p.substr(0, at);
      if (!d.empty()) dirs.emplace_back(d);
      if (at == std::string::npos) break;
      p.erase(0, at + 1);
    }
#ifdef _WIN32
  for (const char* env : {"USERPROFILE", "APPDATA", "LOCALAPPDATA"})
    if (const char* v = std::getenv(env)) {
      const fs::path b(v);
      if (std::string(env) == "USERPROFILE") dirs.push_back(b / ".local" / "bin");
      if (std::string(env) == "APPDATA") dirs.push_back(b / "npm");
      if (std::string(env) == "LOCALAPPDATA") dirs.push_back(b / "Programs" / name);
    }
#else
  if (const char* h = std::getenv("HOME"))
    for (const char* sub : {".local/bin", ".claude/local", ".npm-global/bin", ".bun/bin", ".volta/bin"}) dirs.push_back(fs::path(h) / sub);
  for (const char* d : {"/usr/local/bin", "/opt/homebrew/bin", "/usr/bin"}) dirs.emplace_back(d);
#endif
  std::error_code ec;
  for (const auto& d : dirs)
    for (const auto& n : names) {
      const fs::path p = d / n;
      if (!fs::is_regular_file(p, ec)) continue;
#ifndef _WIN32
      if (::access(p.c_str(), X_OK) != 0) continue;
#endif
      return p;
    }
  return {};
}

json list_models(const std::string& base_url, const std::string& key) {
  std::string origin, path;
  if (!split_url(base_url, &origin, &path))
    throw std::runtime_error("an http:// or https:// address, like http://127.0.0.1:11434/v1 (Ollama) or https://api.openai.com/v1");
  if (!key.empty() && origin.rfind("http://", 0) == 0 && !loopback(origin))
    throw std::runtime_error("Optum sends a key only over https:// (or to this computer)");
  httplib::Client cli(origin);
  cli.set_connection_timeout(8);
  cli.set_read_timeout(20);
  auto res = cli.Get(path + "/models", key_headers(origin, key));
  if (!res) {
    const bool cert = res.error() == httplib::Error::SSLServerVerification || res.error() == httplib::Error::SSLServerHostnameVerification;
    throw std::runtime_error(why_unreachable(base_url, res.error()) + (cert ? "" : ": is the address right, and its server running?"));
  }
  const json r = json::parse(res->body, nullptr, false);
  json ids = json::array();
  if (res->status == 200 && r.is_object())
    for (const auto& m : r.value("data", json::array()))
      if (m.is_object() && m.contains("id") && m["id"].is_string()) ids.push_back(m["id"]);
  if (ids.empty()) {
    if (res->status == 401 || res->status == 403) throw std::runtime_error(base_url + " refused the key (" + std::to_string(res->status) + "): check it");
    throw std::runtime_error(base_url + " answered, but listed no models (" + std::to_string(res->status) + ")");
  }
  return ids;
}

std::string origin_of(const std::string& base_url) {
  std::string origin, path;
  return split_url(base_url, &origin, &path) ? origin : "";
}

// ---------------------------------------------------------------------------- runs and conversations

struct Assistant::Run {
  std::mutex m;
  std::vector<json> events;
  bool done = false;
  std::atomic<bool> cancel{false};
  std::atomic<long long> proc{-1};
  httplib::Client* http = nullptr;  // a request in flight, to cut on stop (under m)
  std::thread th;
  void push(json e) {
    std::lock_guard<std::mutex> l(m);
    if (!done) events.push_back(std::move(e));
  }
  void finish(json e) {
    std::lock_guard<std::mutex> l(m);
    if (done) return;
    events.push_back(std::move(e));
    done = true;
  }
  bool finished() {
    std::lock_guard<std::mutex> l(m);
    return done;
  }
};

struct Assistant::Conversation {
  std::string id, provider, claude_session, title, started;
  json messages = json::array();  // for providers Optum runs the loop for
  json turns = json::array();     // what the person saw: {you, events}, one per message
  std::atomic<bool> busy{false};
};

namespace {

// A conversation's id as new_id() makes them: anything else never names a file.
bool conversation_id(const std::string& id) {
  return id.size() == 16 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}

// The first message, as a title: one line, up to about 60 characters, cut between words.
std::string title_of(const std::string& message) {
  std::string t;
  for (char c : message) t += (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
  t = trim(t);
  if (t.size() <= 60) return t;
  const auto cut = t.rfind(' ', 60);
  return t.substr(0, cut == std::string::npos || cut < 30 ? 60 : cut) + "…";
}

// A run's events as the turn keeps them: without its start, the pieces of text joined, and ending as it
// ended (stopped, when it was stopped before saying so).
json turn_events(const std::vector<json>& events) {
  json out = json::array();
  for (const auto& e : events) {
    if (e["k"] == "start") continue;
    if (e["k"] == "text" && !out.empty() && out.back()["k"] == "text") out.back()["t"] = out.back()["t"].get<std::string>() + e["t"].get<std::string>();
    else out.push_back(e);
  }
  const std::string last = out.empty() ? "" : out.back().value("k", "");
  if (last != "done" && last != "error" && last != "stopped") out.push_back({{"k", "stopped"}});
  return out;
}

}  // namespace

fs::path Assistant::conversation_file(const std::string& id) const { return opt_.data / "conversations" / (id + ".json"); }

// Written whole, then moved into place: a crash never leaves half a conversation.
void Assistant::save(const Conversation& c) const {
  const json j = {{"id", c.id}, {"provider", c.provider}, {"title", c.title}, {"started", c.started}, {"updated", now_utc()},
                  {"claude_session", c.claude_session}, {"messages", c.messages}, {"turns", c.turns}};
  const fs::path file = conversation_file(c.id), tmp = file.string() + ".tmp";
  std::error_code ec;
  fs::create_directories(file.parent_path(), ec);
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f || !(f << j.dump(1))) return;  // not kept: the conversation goes on in memory
  }
  fs::rename(tmp, file, ec);
}

json Assistant::conversations() const {
  std::vector<json> list;
  std::error_code ec;
  for (const auto& f : fs::directory_iterator(opt_.data / "conversations", ec)) {
    if (f.path().extension() != ".json" || !conversation_id(f.path().stem().string())) continue;
    std::ifstream in(f.path());
    const json j = json::parse(in, nullptr, false);
    if (!j.is_object()) continue;
    list.push_back({{"id", f.path().stem().string()}, {"title", str(j, "title")}, {"provider", str(j, "provider")},
                    {"started", str(j, "started")}, {"updated", str(j, "updated")}, {"turns", member(j, "turns").size()}});
  }
  std::sort(list.begin(), list.end(), [](const json& a, const json& b) { return a["updated"].get<std::string>() > b["updated"].get<std::string>(); });
  return list;
}

json Assistant::conversation(const std::string& id) const {
  if (!conversation_id(id)) return json();
  std::ifstream in(conversation_file(id));
  const json j = in ? json::parse(in, nullptr, false) : json();
  if (!j.is_object()) return json();
  return {{"id", id}, {"title", str(j, "title")}, {"provider", str(j, "provider")}, {"turns", member(j, "turns").is_array() ? j["turns"] : json::array()}};
}

bool Assistant::forget(const std::string& id) {
  if (!conversation_id(id)) return false;
  std::lock_guard<std::mutex> l(mu_);
  const auto it = conversations_.find(id);
  if (it != conversations_.end()) {
    if (it->second->busy) return false;
    conversations_.erase(it);
  }
  std::error_code ec;
  return fs::remove(conversation_file(id), ec);
}

Assistant::Assistant(Options o) : opt_(std::move(o)) {}

Assistant::~Assistant() {
  std::lock_guard<std::mutex> l(mu_);
  for (auto& [id, r] : runs_) {
    r->cancel = true;
    kill_process(r->proc.load());
    if (r->th.joinable()) r->th.join();
  }
}

// The keys the person gave, by service origin: kept in the data folder, readable by them only, and never sent
// back to the page.
json Assistant::keys() const {
  const json k = [&] {
    std::ifstream f(opt_.data / "assistant-keys.json");
    return f ? json::parse(f, nullptr, false) : json::object();
  }();
  return k.is_object() ? k : json::object();
}

std::string Assistant::key_for(const std::string& base_url) const {
  const json k = keys();
  const std::string o = origin_of(base_url);
  return k.contains(o) && k[o].is_string() ? k[o].get<std::string>() : "";
}

bool Assistant::has_key(const std::string& base_url) const { return !key_for(base_url).empty(); }

void Assistant::set_key(const std::string& base_url, const std::string& key) {
  const std::string o = origin_of(base_url);
  if (o.empty()) throw std::runtime_error("the service's address first");
  if (key.size() > 400 || key.find_first_of(" \t\r\n") != std::string::npos) throw std::runtime_error("that doesn't look like a key");
  if (!key.empty() && o.rfind("http://", 0) == 0 && !loopback(o))
    throw std::runtime_error("Optum sends a key only over https:// (or to this computer): use the service's https:// address");
  json k = keys();
  if (key.empty()) k.erase(o);
  else k[o] = key;
  const fs::path file = opt_.data / "assistant-keys.json", tmp = opt_.data / "assistant-keys.json.tmp";
  if (k.empty()) {
    std::error_code ec;
    fs::remove(file, ec);
    return;
  }
  {
    std::ofstream f(tmp, std::ios::trunc);
    if (!f) throw std::runtime_error("couldn't save the key in the data folder");
    f << k.dump(1);
  }
  std::error_code ec;
  fs::permissions(tmp, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
  fs::rename(tmp, file, ec);
  if (ec) throw std::runtime_error("couldn't save the key: " + ec.message());
}

json Assistant::providers(const json& settings) const {
  const fs::path claude = opt_.claude_program.empty() ? find_program("claude") : fs::path(opt_.claude_program);
  const json oa = settings.value("openai", json::object());
  const std::string url = oa.value("base_url", ""), model = oa.value("model", "");
  std::string host, path;
  const bool url_ok = split_url(url, &host, &path);
  const bool key = url_ok && has_key(url);
  return json::array({
      {{"id", "claude-code"}, {"name", "Claude Code"}, {"ready", !claude.empty()}, {"program", claude.string()},
       {"detail", !claude.empty() ? "Your own Claude Code, signed in to your account. Optum runs it with no access to your files or "
                                    "commands: only Optum's tools."
                                  : "Not found on this computer. Install Claude Code and sign in (claude.com/claude-code), then come back."}},
      {{"id", "openai"}, {"name", "A model you choose"}, {"ready", url_ok && !model.empty()}, {"base_url", url}, {"model", model},
       {"key", key}, {"local", url_ok && loopback(host)}, {"services", services()},
       {"detail", "A model on this computer or your network (Ollama, LM Studio, llama.cpp, vLLM), or a service with your own key "
                  "(OpenAI, Anthropic, Google Gemini, OpenRouter, or any OpenAI-compatible API). Optum runs the conversation and "
                  "the tools itself; what you write and what the tools return go to that address."}},
  });
}

std::string Assistant::start(const json& settings, const std::string& provider, const std::string& conversation, const std::string& message) {
  if (provider != "claude-code" && provider != "openai") throw std::runtime_error("no provider named \"" + provider + "\"");
  if (message.empty() || message.size() > 8000) throw std::runtime_error("a message, up to 8,000 characters");
  std::shared_ptr<Conversation> conv;
  auto run = std::make_shared<Run>();
  const std::string run_id = new_id();
  {
    std::lock_guard<std::mutex> l(mu_);
    if (!conversation.empty()) {
      auto it = conversations_.find(conversation);
      if (it == conversations_.end()) {  // one from before Optum restarted: carried on from where it was saved
        std::ifstream in(conversation_id(conversation) ? conversation_file(conversation) : fs::path());
        const json j = in ? json::parse(in, nullptr, false) : json();
        if (!j.is_object()) throw std::runtime_error("that conversation isn't here any more: start a new one");
        auto c = std::make_shared<Conversation>();
        c->id = conversation;
        c->provider = str(j, "provider");
        c->claude_session = str(j, "claude_session");
        c->title = str(j, "title");
        c->started = str(j, "started");
        if (member(j, "messages").is_array()) c->messages = j["messages"];
        if (member(j, "turns").is_array()) c->turns = j["turns"];
        it = conversations_.emplace(conversation, c).first;
      }
      conv = it->second;
      if (conv->provider != provider) throw std::runtime_error("a conversation keeps its AI: start a new one to switch");
    } else {
      conv = std::make_shared<Conversation>();
      conv->id = new_id();
      conv->provider = provider;
      conv->title = title_of(message);
      conv->started = now_utc();
      conversations_[conv->id] = conv;
    }
    if (conv->busy.exchange(true)) throw std::runtime_error("it's still answering: wait, or stop it");
    // Keep the last runs only.
    for (auto it = runs_.begin(); runs_.size() > 40 && it != runs_.end();) {
      if (it->second->finished()) {
        if (it->second->th.joinable()) it->second->th.join();
        it = runs_.erase(it);
      } else ++it;
    }
    runs_[run_id] = run;
  }
  run->push({{"k", "start"}, {"conversation", conv->id}});
  // When a run ends, however it ends: its turn kept and saved, then the conversation freed. Before the last
  // event, since the page may send the next message as soon as it sees it. Once per run.
  auto keep = [this, run, conv, message, kept = std::make_shared<std::atomic<bool>>(false)](const json* last) {
    if (kept->exchange(true)) return;
    std::vector<json> events;
    {
      std::lock_guard<std::mutex> l(run->m);
      events = run->events;
    }
    if (last) events.push_back(*last);
    conv->turns.push_back({{"you", message}, {"events", turn_events(events)}});
    save(*conv);
    conv->busy = false;
  };

  if (provider == "claude-code") {
    run->th = std::thread([this, run, conv, message, keep] {
      auto end = [&](json e) { keep(&e); run->finish(std::move(e)); };
      const fs::path claude = opt_.claude_program.empty() ? find_program("claude") : fs::path(opt_.claude_program);
      if (claude.empty()) {
        end({{"k", "error"}, {"t", "Claude Code isn't installed here, or Optum can't find it. Install it and sign in, then try again."}});
        return;
      }
      const fs::path cfg = opt_.data / "assistant-mcp.json", prompt = opt_.data / "assistant-prompt.txt", err = opt_.data / "assistant-stderr.log";
      json args = json::array();
      for (std::size_t i = 1; i < opt_.mcp_command.size(); ++i) args.push_back(opt_.mcp_command[i]);
      write_text(cfg, json{{"mcpServers", {{"optum-audit", {{"command", opt_.mcp_command.empty() ? "optum-audit" : opt_.mcp_command[0]}, {"args", args}}}}}}.dump(1));
      write_text(prompt, kSystemPrompt);
      std::vector<std::string> argv = {claude.string(), "-p", "--output-format", "stream-json", "--verbose", "--include-partial-messages",
                                       "--tools", "", "--strict-mcp-config", "--mcp-config", cfg.string(),
                                       "--allowedTools", std::string(kMcpPrefix) + "list_tools," + kMcpPrefix + "propose_decision",
                                       "--append-system-prompt-file", prompt.string()};
      if (!conv->claude_session.empty()) {
        argv.push_back("--resume");
        argv.push_back(conv->claude_session);
      }
      bool ended = false;
      const int code = stream_process(argv, message, opt_.data, err, [&](const std::string& l) {
        if (run->cancel) return;
        const json j = json::parse(l, nullptr, false);
        std::string sess;
        for (auto& e : claude_events(j, &sess)) {
          if (e["k"] == "done" || e["k"] == "error") ended = true;
          if (e["k"] != "done") run->push(e);  // done: once the process has exited and the conversation is free
        }
        if (!sess.empty()) conv->claude_session = sess;
      }, &run->proc);
      if (!run->cancel) {
        if (code == -1 && !ended) end({{"k", "error"}, {"t", "Claude Code couldn't be started."}});
        else if (code != 0 && !ended) end({{"k", "error"}, {"t", "Claude Code stopped: " + read_tail(err)}});
        else end({{"k", "done"}});
      }
      keep(nullptr);  // stopped
    });
  } else {
    const json oa = settings.value("openai", json::object());
    const std::string key = key_for(oa.value("base_url", ""));
    run->th = std::thread([this, run, conv, message, oa, key, keep] {
      auto end = [&](json e) { keep(&e); run->finish(std::move(e)); };
      std::string host, path;
      const std::string url = oa.value("base_url", ""), model = oa.value("model", "");
      if (!split_url(url, &host, &path) || model.empty()) {
        end({{"k", "error"}, {"t", "Choose the model's address (http:// or https://) and its name first."}});
        return;
      }
      if (!key.empty() && host.rfind("http://", 0) == 0 && !loopback(host)) {
        end({{"k", "error"}, {"t", "Optum sends a key only over https:// (or to this computer)."}});
        return;
      }
      if (conv->messages.empty()) conv->messages.push_back({{"role", "system"}, {"content", kSystemPrompt}});
      conv->messages.push_back({{"role", "user"}, {"content", message}});
      json tools = json::array();
      for (const auto& t : opt_.tools.schemas ? opt_.tools.schemas() : json::array())
        tools.push_back({{"type", "function"}, {"function", {{"name", t["name"]}, {"description", t["description"]}, {"parameters", t["inputSchema"]}}}});
      httplib::Client cli(host);
      cli.set_connection_timeout(10);
      cli.set_read_timeout(600);  // a local model can take minutes
      cli.set_default_headers(key_headers(host, key));
      {
        std::lock_guard<std::mutex> l(run->m);
        run->http = &cli;
      }
      struct Forget {  // the client goes with this thread: stop() mustn't reach it after
        Run& r;
        ~Forget() {
          std::lock_guard<std::mutex> l(r.m);
          r.http = nullptr;
        }
      } forget{*run};
      bool finished = false;
      for (int round = 0; round < 8 && !run->cancel; ++round) {
        json body = {{"model", model}, {"messages", conv->messages}, {"stream", false}};
        if (!tools.empty()) body["tools"] = tools;
        auto res = cli.Post(path + "/chat/completions", body.dump(), "application/json");
        if (run->cancel) break;
        if (!res) {
          std::string why = why_unreachable(url, res.error());
          why[0] = 'C';
          end({{"k", "error"}, {"t", why + ". Is the address right, and its server running?"}});
          finished = true;
          break;
        }
        const json r = json::parse(res->body, nullptr, false);
        if (res->status != 200 || !r.is_object() || !r.contains("choices") || r["choices"].empty()) {
          std::string why = r.is_object() && r.contains("error") ? (r["error"].is_object() ? r["error"].value("message", "") : r["error"].dump()) : res->body;
          if (res->status == 401 || res->status == 403) why = "it refused the key (" + std::to_string(res->status) + "). " + why;
          end({{"k", "error"}, {"t", "The model's server said: " + shorten(redact(why, key), 300)}});
          finished = true;
          break;
        }
        const json msg = r["choices"][0].value("message", json::object());
        for (const char* k : {"reasoning", "reasoning_content"})
          if (msg.contains(k) && msg[k].is_string() && !msg[k].get<std::string>().empty()) run->push({{"k", "thinking"}});
        const std::string raw = msg.value("content", json()).is_string() ? msg["content"].get<std::string>() : "";
        if (raw.find("<think>") != std::string::npos) run->push({{"k", "thinking"}});
        const std::string text = strip_thinking(raw);
        if (!text.empty()) run->push({{"k", "text"}, {"t", text}});
        json assistant = {{"role", "assistant"}, {"content", text}};
        const json calls = msg.value("tool_calls", json::array());
        if (calls.is_array() && !calls.empty()) assistant["tool_calls"] = calls;
        conv->messages.push_back(assistant);
        if (!calls.is_array() || calls.empty()) {
          end({{"k", "done"}});
          finished = true;
          break;
        }
        for (const auto& c : calls) {
          const json fn = c.value("function", json::object());
          const std::string name = fn.value("name", ""), id = c.value("id", new_id());
          json args = fn.value("arguments", json());
          if (args.is_string()) args = json::parse(args.get<std::string>(), nullptr, false);
          if (!args.is_object()) args = json::object();
          run->push({{"k", "tool"}, {"id", id}, {"name", name}, {"input", args}});
          std::string out;
          bool failed = false;
          try {
            out = opt_.tools.call(name, args);
          } catch (const std::exception& e) {
            out = e.what();
            failed = true;
          }
          run->push({{"k", "tool_result"}, {"id", id}, {"error", failed}, {"t", shorten(out)}});
          conv->messages.push_back({{"role", "tool"}, {"tool_call_id", id}, {"content", out}});
        }
      }
      if (!finished && !run->cancel) end({{"k", "error"}, {"t", "It used its tools eight times without answering; ask again, more narrowly."}});
      keep(nullptr);  // stopped
    });
  }
  return run_id;
}

json Assistant::poll(const std::string& run, std::size_t after) {
  std::shared_ptr<Run> r;
  {
    std::lock_guard<std::mutex> l(mu_);
    auto it = runs_.find(run);
    if (it == runs_.end()) return json();
    r = it->second;
  }
  std::lock_guard<std::mutex> l(r->m);
  json ev = json::array();
  for (std::size_t i = after; i < r->events.size(); ++i) ev.push_back(r->events[i]);
  return {{"events", ev}, {"next", r->events.size()}, {"done", r->done}};
}

bool Assistant::stop(const std::string& run) {
  std::shared_ptr<Run> r;
  {
    std::lock_guard<std::mutex> l(mu_);
    auto it = runs_.find(run);
    if (it == runs_.end()) return false;
    r = it->second;
  }
  r->cancel = true;
  kill_process(r->proc.load());
  {
    std::lock_guard<std::mutex> l(r->m);
    if (r->http) r->http->stop();  // a request in flight ends now, not when the model answers
  }
  r->finish({{"k", "stopped"}});
  return true;
}

}  // namespace optum
