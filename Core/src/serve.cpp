#include "optum/serve.hpp"

#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <atomic>
#include <chrono>
#include <fstream>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <regex>
#include <sstream>
#include <thread>

#include "optum/ir.hpp"
#include "optum/suite.hpp"

#define CPPHTTPLIB_THREAD_POOL_COUNT 16
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wuseless-cast"
#pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
#include <httplib.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace optum {

namespace {

using ojson = nlohmann::ordered_json;
using Clock = std::chrono::steady_clock;

constexpr int kIterations = 600000;  // PBKDF2-SHA256 (OWASP's floor for it)
constexpr int kMaxFailures = 5;      // then the account waits
constexpr auto kLockout = std::chrono::minutes(15);
constexpr int kSourceFailures = 20;           // from one address in kLockout, any names: then it waits
constexpr std::size_t kMaxSources = 4096;     // addresses remembered at once; past that, everyone waits
constexpr int kGlobalFailures = 100;          // checked passwords that failed, a minute, all addresses together
constexpr std::size_t kMaxLoginBody = 4096;   // a sign-in is a name and a password
constexpr std::size_t kMaxPassword = 1024;
constexpr std::size_t kMaxBody = 8u << 20;    // any request

// ---------------------------------------------------------------------------------------------
// Users

std::string hex(const unsigned char* p, std::size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (std::size_t i = 0; i < n; ++i) {
    s += d[p[i] >> 4];
    s += d[p[i] & 15];
  }
  return s;
}

std::string random_hex(std::size_t bytes) {
  std::vector<unsigned char> b(bytes);
  if (RAND_bytes(b.data(), static_cast<int>(bytes)) != 1) throw IrError("no randomness from OpenSSL");
  return hex(b.data(), bytes);
}

std::string pbkdf2(const std::string& password, const std::string& salt, int iterations) {
  unsigned char out[32];
  if (PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), reinterpret_cast<const unsigned char*>(salt.data()),
                        static_cast<int>(salt.size()), iterations, EVP_sha256(), sizeof out, out) != 1) {
    throw IrError("password hashing failed");
  }
  return hex(out, sizeof out);
}

bool same(const std::string& a, const std::string& b) {
  return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

ojson read_users(const std::filesystem::path& file) {
  std::ifstream in(file);
  if (!in) return {{"users", ojson::object()}};
  ojson u = ojson::parse(in);
  if (!u.contains("users")) u["users"] = ojson::object();
  return u;
}

void write_users(const std::filesystem::path& file, const ojson& u) {
  // Written whole to a new file readable by its owner only, then moved over the old one. A folder
  // that isn't there yet (~/.config/optum on a new machine) is made, for its owner only.
  const auto dir = file.parent_path();
  if (!dir.empty() && !std::filesystem::exists(dir)) {
    std::filesystem::create_directories(dir);
    std::filesystem::permissions(dir, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace);
  }
  const auto tmp = file.string() + ".tmp";
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) throw IrError(tmp + ": cannot write (" + std::strerror(errno) + ")");
  const std::string text = u.dump(1) + "\n";
  const bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
  ::close(fd);
  if (!ok) throw IrError(tmp + ": cannot write (" + std::strerror(errno) + ")");
  std::filesystem::rename(tmp, file);
}

void check_name(const std::string& name) {
  static const std::regex ok("[A-Za-z0-9._-]{1,64}");
  if (!std::regex_match(name, ok)) throw IrError("a user name is 1 to 64 letters, digits, '.', '_' or '-'");
}

// ---------------------------------------------------------------------------------------------
// The server's state

struct Session {
  std::string user, role;
  Clock::time_point expires;
};

struct Failures {
  int count = 0;
  Clock::time_point first{};  // the window's start: counts older than kLockout are forgotten
  Clock::time_point until{};  // locked until, once count reaches the limit
};

// One more failure in a window that restarts kLockout after it began, or locks until kLockout from now.
void add_failure(Failures& f, int limit, Clock::time_point now) {
  if (now >= f.until && (f.count >= limit || now - f.first >= kLockout)) f = {};
  if (f.count == 0) f.first = now;
  if (++f.count >= limit) f.until = now + kLockout;
}

bool locked(const std::map<std::string, Failures>& m, const std::string& key, int limit, Clock::time_point now) {
  const auto it = m.find(key);
  return it != m.end() && it->second.count >= limit && now < it->second.until;
}

// Forget windows that have ended, so the maps hold only what's live.
void prune(std::map<std::string, Failures>& m, Clock::time_point now) {
  std::erase_if(m, [&](const auto& kv) { return now >= kv.second.until && now - kv.second.first >= kLockout; });
}

struct State {
  std::mutex mu;
  std::map<std::string, std::string> files;  // the suite
  ojson mock;                                 // data.json, changed by the mock's PUTs and POSTs
  long long version = 0;
  std::string error;                          // the last failed build, if the latest failed
  std::map<std::string, Session> sessions;    // token -> session
  std::map<std::string, Failures> failures;   // existing user name -> failed sign-ins
  std::map<std::string, Failures> sources;    // address -> failed sign-ins, any name
  std::deque<Clock::time_point> recent;       // checked passwords that failed, the last minute
};

std::string read_file(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) throw IrError(p.string() + ": cannot open");
  std::ostringstream s;
  s << in.rdbuf();
  return s.str();
}

// What the suite is built from, as one string: a change to any of it is a change to this.
std::string fingerprint(const ServeOptions& opt) {
  std::ostringstream s;
  auto add = [&](const std::filesystem::path& p) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(p, ec);
    const auto time = std::filesystem::last_write_time(p, ec);
    s << p.string() << '|' << (ec ? 0 : size) << '|' << (ec ? 0 : time.time_since_epoch().count()) << '\n';
  };
  add(opt.model);
  if (!opt.dev_template.empty()) add(opt.dev_template);
  std::error_code ec;
  std::vector<std::filesystem::path> recs;
  for (std::filesystem::recursive_directory_iterator it(opt.recordings, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->is_regular_file()) recs.push_back(it->path());
  }
  std::sort(recs.begin(), recs.end());
  for (const auto& p : recs) add(p);
  return s.str();
}

void rebuild(const ServeOptions& opt, State& st) {
  try {
    SuiteInputs si;
    si.model = ojson::parse(read_file(opt.model));
    si.recordings = opt.recordings;
    if (!opt.dev_template.empty()) si.template_html = read_file(opt.dev_template);
    auto files = build_suite(si);
    ojson mock = ojson::parse(files.at("data.json"));
    std::lock_guard lock(st.mu);
    st.files = std::move(files);
    st.mock = std::move(mock);
    st.error.clear();
    ++st.version;
    if (opt.log) opt.log("suite built (version " + std::to_string(st.version) + ")");
  } catch (const std::exception& e) {
    std::lock_guard lock(st.mu);
    st.error = e.what();
    ++st.version;  // open pages reload and show what failed
    if (opt.log) opt.log(std::string("suite build failed, still serving the last good one: ") + e.what());
  }
}

std::string cookie(const httplib::Request& req, const std::string& name) {
  const std::string all = req.get_header_value("Cookie");
  std::size_t at = 0;
  while (at < all.size()) {
    const auto end = all.find(';', at);
    std::string part = all.substr(at, end == std::string::npos ? std::string::npos : end - at);
    part.erase(0, part.find_first_not_of(' '));
    if (part.starts_with(name + "=")) return part.substr(name.size() + 1);
    if (end == std::string::npos) break;
    at = end + 1;
  }
  return "";
}

void reply_json(httplib::Response& res, int status, const ojson& body) {
  res.status = status;
  res.set_header("Cache-Control", "no-store");
  res.set_content(body.dump(), "application/json");
}

const char* kLoginPage = R"HTML(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>Sign in: Optum</title>
<style>
:root { color-scheme: light dark; --page: #f9f9f7; --surface: #fcfcfb; --text: #0b0b0b; --muted: #52514e; --border: rgba(11,11,11,0.12); --accent: #2a78d6; }
@media (prefers-color-scheme: dark) { :root { --page: #0d0d0d; --surface: #1a1a19; --text: #f0efec; --muted: #c3c2b7; --border: rgba(255,255,255,0.12); --accent: #3987e5; } }
body { margin: 0; min-height: 100vh; display: grid; place-items: center; background: var(--page); color: var(--text); font: 14px/1.45 system-ui, sans-serif; }
form { background: var(--surface); border: 1px solid var(--border); border-radius: 10px; padding: 24px; width: 300px; }
h1 { font-size: 18px; margin: 0 0 16px; } label { display: block; color: var(--muted); margin: 10px 0 4px; }
input { width: 100%; box-sizing: border-box; padding: 8px; border: 1px solid var(--border); border-radius: 6px; background: var(--page); color: var(--text); font: inherit; }
button { margin-top: 16px; width: 100%; padding: 9px; border: 0; border-radius: 6px; background: var(--accent); color: #fff; font: inherit; cursor: pointer; }
#msg { color: var(--muted); min-height: 1.4em; margin: 10px 0 0; }
</style></head><body>
<form id="f"><h1>Optum</h1>
<label for="u">User</label><input id="u" autocomplete="username" required>
<label for="p">Password</label><input id="p" type="password" autocomplete="current-password" required>
<button type="submit">Sign in</button><p id="msg" role="status"></p></form>
<script>
document.getElementById("f").addEventListener("submit", async e => {
  e.preventDefault();
  const r = await fetch("/api/login", { method: "POST", headers: { "content-type": "application/json" },
    body: JSON.stringify({ user: document.getElementById("u").value, password: document.getElementById("p").value }) });
  if (r.ok) { location.href = "/suite/"; return; }
  document.getElementById("msg").textContent = (await r.json().catch(() => ({}))).error || "Sign-in failed.";
});
</script></body></html>
)HTML";

// Added to the suite's page by the server (not part of the page itself): who's signed in, signing
// out, the last build's failure if any, and reloading when the suite is rebuilt.
const char* kServedBar = R"HTML(<div id="optum-served" style="position:fixed;right:12px;bottom:12px;z-index:9;font:12px system-ui,sans-serif;background:#0b0b0b;color:#f0efec;padding:6px 10px;border-radius:8px;opacity:.9">
<span id="optum-who"></span> &middot; <a id="optum-out" href="#" style="color:inherit">sign out</a><span id="optum-err" style="display:block;color:#f2b8b5"></span></div>
<script>
(() => {
  let seen = null;
  // A page with a place for it (#optum-slot) shows who's signed in there instead of in the corner.
  const slot = document.getElementById("optum-slot"), bar = document.getElementById("optum-served");
  if (slot) { bar.removeAttribute("style"); bar.style.font = "inherit"; slot.append(bar); }
  fetch("/api/me").then(r => r.json()).then(me => {
    document.getElementById("optum-who").textContent = me.user + " (" + me.role + ")";
    document.getElementById("optum-err").textContent = me.error ? "last build failed: " + me.error : "";
  });
  document.getElementById("optum-out").addEventListener("click", async e => {
    e.preventDefault();
    await fetch("/api/logout", { method: "POST", headers: { "content-type": "application/json" }, body: "{}" });
    location.href = "/login";
  });
  setInterval(async () => {
    const r = await fetch("/api/version").catch(() => null);
    if (!r) return;
    if (r.status === 401) { location.href = "/login"; return; }
    const v = (await r.json()).version;
    if (seen !== null && v !== seen) location.reload();
    seen = v;
  }, 1500);
})();
</script>
)HTML";

// The mock back end, as mock_server.py does it, over the shared in-memory data.
void mock(State& st, const httplib::Request& req, httplib::Response& res, const std::string& path) {
  std::lock_guard lock(st.mu);
  ojson* res_def = nullptr;
  std::string rid;
  bool with_id = false;
  for (auto& r : st.mock["resources"]) {
    const std::string base = r.value("base", "");
    if (path == base || path == base + "/") {
      res_def = &r;
      break;
    }
    if (path.starts_with(base + "/")) {
      std::string rest = path.substr(base.size() + 1);
      if (!rest.empty() && rest.back() == '/') rest.pop_back();
      if (!rest.empty() && rest.find('/') == std::string::npos) {
        res_def = &r;
        rid = rest;
        with_id = true;
        break;
      }
    }
  }
  if (!res_def) return reply_json(res, 404, {{"error", "no such endpoint in this mock"}});
  ojson& r = *res_def;
  ojson& records = r["records"];
  if (req.method == "GET") {
    if (!with_id) {
      ojson list = ojson::array();
      for (const auto& [k, v] : records.items()) {
        (void)k;
        list.push_back(v);
      }
      return reply_json(res, 200, list);
    }
    if (!records.contains(rid)) return reply_json(res, 404, {{"error", "no " + r.value("name", "") + " " + rid}});
    return reply_json(res, 200, records[rid]);
  }
  ojson body;
  try {
    body = req.body.empty() ? ojson::object() : ojson::parse(req.body);
  } catch (const std::exception&) {
    return reply_json(res, 400, {{"error", "the body isn't JSON"}});
  }
  if (!body.is_object()) return reply_json(res, 400, {{"error", "the body isn't a JSON object"}});
  const ojson& transitions = r["transitions"];
  auto allowed_from = [&](const ojson& from) {
    ojson to = ojson::array();
    for (const auto& t : transitions) {
      if (t[0] == from) to.push_back(t[1]);
    }
    return to;
  };
  if (req.method == "PUT" || req.method == "PATCH") {
    if (!with_id || !records.contains(rid)) return reply_json(res, 404, {{"error", "no such record"}});
    ojson& rec = records[rid];
    if (body.contains("status") && !body["status"].is_null() && body["status"] != rec.value("status", ojson())) {
      const ojson from = rec.value("status", ojson());
      const bool seen = std::any_of(transitions.begin(), transitions.end(),
                                    [&](const ojson& t) { return t[0] == from && t[1] == body["status"]; });
      if (!seen) {
        const std::string f = from.is_string() ? from.get<std::string>() : from.dump();
        const std::string to = body["status"].is_string() ? body["status"].get<std::string>() : body["status"].dump();
        return reply_json(res, 409, {{"error", f + " -> " + to + " was never seen; allowed from " + f + ": " + allowed_from(from).dump()},
                                     {"allowed", allowed_from(from)}});
      }
    }
    for (const auto& [k, v] : body.items()) rec[k] = v;
    return reply_json(res, 200, rec);
  }
  if (req.method == "POST") {
    if (with_id) return reply_json(res, 404, {{"error", "no such endpoint in this mock"}});
    const ojson& states = r["states"];
    const ojson first = states.empty() ? ojson() : states[0];
    if (!first.is_null() && body.contains("status") && body["status"] != first) {
      return reply_json(res, 409, {{"error", "a new record in " + r.value("base", "") + " starts as " + first.get<std::string>()}});
    }
    long long top = 0;
    for (const auto& [k, v] : records.items()) {
      (void)v;
      if (!k.empty() && std::all_of(k.begin(), k.end(), [](char c) { return c >= '0' && c <= '9'; })) top = std::max(top, std::stoll(k));
    }
    ojson rec = body;
    rec["id"] = top + 1;
    if (!first.is_null()) rec["status"] = first;
    records[std::to_string(top + 1)] = rec;
    return reply_json(res, 201, rec);
  }
  reply_json(res, 405, {{"error", "the mock answers GET, POST, PUT and PATCH"}});
}

std::string content_type(const std::string& name) {
  if (name.ends_with(".html")) return "text/html; charset=utf-8";
  if (name.ends_with(".json")) return "application/json";
  return "text/plain; charset=utf-8";  // types.ts, mock_server.py: shown as text, never run
}

}  // namespace

// -----------------------------------------------------------------------------------------------

void users_add(const std::filesystem::path& file, const std::string& name, const std::string& role, const std::string& password) {
  check_name(name);
  if (role != "admin" && role != "viewer") throw IrError("a role is admin or viewer");
  if (password.size() < 12) throw IrError("a password is at least 12 characters");
  ojson u = read_users(file);
  const std::string salt = random_hex(16);
  u["users"][name] = {{"role", role}, {"algorithm", "pbkdf2-sha256"}, {"iterations", kIterations}, {"salt", salt},
                      {"hash", pbkdf2(password, salt, kIterations)}};
  write_users(file, u);
}

bool users_remove(const std::filesystem::path& file, const std::string& name) {
  ojson u = read_users(file);
  if (!u["users"].contains(name)) return false;
  u["users"].erase(name);
  write_users(file, u);
  return true;
}

ojson users_list(const std::filesystem::path& file) {
  ojson out = ojson::array();
  const ojson all = read_users(file);  // kept alive for the loop (a temporary's member wouldn't be)
  for (const auto& [name, rec] : all["users"].items()) out.push_back({{"user", name}, {"role", rec.value("role", "")}});
  return out;
}

int serve(const ServeOptions& opt) {
  const ojson users = read_users(opt.users);
  if (std::none_of(users["users"].begin(), users["users"].end(), [](const ojson& u) { return u.value("role", "") == "admin"; })) {
    throw IrError(opt.users.string() + ": no admin yet; add one first: optum users add NAME --role admin --users " + opt.users.string());
  }
  State st;
  rebuild(opt, st);
  if (!st.error.empty()) throw IrError("the suite can't be built: " + st.error);

  std::atomic<bool> running = true;
  std::thread watcher([&] {
    std::string last = fingerprint(opt);
    while (running) {
      std::this_thread::sleep_for(std::chrono::seconds(1));
      std::string now = fingerprint(opt);
      if (now == last) continue;
      // Still changing (a recording being written)? Wait until it settles.
      while (running) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        std::string again = fingerprint(opt);
        if (again == now) break;
        now = std::move(again);
      }
      last = now;
      rebuild(opt, st);
    }
  });

  httplib::Server svr;
  svr.set_payload_max_length(kMaxBody);
  const std::string cookie_flags = std::string("; Path=/; HttpOnly; SameSite=Strict") + (opt.secure_cookies ? "; Secure" : "");

  // Who's asking: the session behind the request's cookie, if it's live.
  auto session_of = [&](const httplib::Request& req) -> std::optional<Session> {
    const std::string token = cookie(req, "optum_session");
    if (token.empty()) return std::nullopt;
    std::lock_guard lock(st.mu);
    const auto it = st.sessions.find(token);
    if (it == st.sessions.end()) return std::nullopt;
    if (Clock::now() > it->second.expires) {
      st.sessions.erase(it);
      return std::nullopt;
    }
    return it->second;
  };

  svr.set_post_routing_handler([](const httplib::Request&, httplib::Response& res) {
    res.set_header("X-Content-Type-Options", "nosniff");
    res.set_header("Referrer-Policy", "no-referrer");
    res.set_header("X-Frame-Options", "DENY");
    res.set_header("Content-Security-Policy",
                   "default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; "
                   "frame-ancestors 'none'; base-uri 'none'; form-action 'self'");
  });

  // Every request but signing in needs a session; every change needs a JSON body (a cross-site form
  // can't send one, so no other site can make a signed-in browser change anything).
  svr.set_pre_routing_handler([&](const httplib::Request& req, httplib::Response& res) {
    const bool changes = req.method != "GET" && req.method != "HEAD";
    if (changes && !req.get_header_value("Content-Type").starts_with("application/json")) {
      reply_json(res, 415, {{"error", "changes are sent as JSON (Content-Type: application/json)"}});
      return httplib::Server::HandlerResponse::Handled;
    }
    if (req.path == "/login" || req.path == "/api/login") return httplib::Server::HandlerResponse::Unhandled;
    if (session_of(req)) return httplib::Server::HandlerResponse::Unhandled;
    if (req.path.starts_with("/api/") || req.path.starts_with("/mock/")) {
      reply_json(res, 401, {{"error", "sign in first"}});
    } else {
      res.status = 302;
      res.set_header("Location", "/login");
    }
    return httplib::Server::HandlerResponse::Handled;
  });

  svr.Get("/login", [](const httplib::Request&, httplib::Response& res) { res.set_content(kLoginPage, "text/html; charset=utf-8"); });

  svr.Post("/api/login", [&](const httplib::Request& req, httplib::Response& res) {
    if (req.body.size() > kMaxLoginBody) return reply_json(res, 413, {{"error", "a sign-in is a name and a password"}});
    ojson body;
    try {
      body = ojson::parse(req.body);
    } catch (const std::exception&) {
      return reply_json(res, 400, {{"error", "the body isn't JSON"}});
    }
    if (!body.is_object() || !body.value("user", ojson()).is_string() || !body.value("password", ojson()).is_string()) {
      return reply_json(res, 400, {{"error", "a sign-in is {\"user\": ..., \"password\": ...}"}});
    }
    const std::string name = body.value("user", ""), password = body.value("password", "");
    if (password.size() > kMaxPassword) return reply_json(res, 400, {{"error", "the password is too long"}});
    // Behind the tunnel every request comes from 127.0.0.1: the visitor's address is the one Cloudflare
    // sets. (Only local programs can reach the port, so only they could set it otherwise.)
    const std::string source = req.has_header("CF-Connecting-IP") ? req.get_header_value("CF-Connecting-IP").substr(0, 64) : req.remote_addr;
    const auto too_many = [&] { return reply_json(res, 429, {{"error", "too many failed sign-ins: try again in a few minutes"}}); };
    bool well_formed = true;
    try {
      check_name(name);
    } catch (const IrError&) {
      well_formed = false;
    }
    {
      std::lock_guard lock(st.mu);
      const auto now = Clock::now();
      while (!st.recent.empty() && now - st.recent.front() >= std::chrono::minutes(1)) st.recent.pop_front();
      if (st.recent.size() >= static_cast<std::size_t>(kGlobalFailures)) return too_many();
      if (locked(st.sources, source, kSourceFailures, now)) return too_many();
      if (!st.sources.contains(source) && st.sources.size() >= kMaxSources) {
        prune(st.sources, now);
        if (st.sources.size() >= kMaxSources) return too_many();
      }
      // A name no account can have: refused without the hash, and never logged.
      if (!well_formed) {
        add_failure(st.sources[source], kSourceFailures, now);
        return reply_json(res, 401, {{"error", "wrong user or password"}});
      }
      if (locked(st.failures, name, kMaxFailures, now)) return too_many();
    }
    // The hash is always worked out (a dummy one for an unknown name), so a wrong name and a wrong
    // password take as long as each other.
    const ojson all = read_users(opt.users);
    const bool known = all["users"].contains(name);
    const ojson rec = known ? all["users"][name] : ojson{{"salt", "0"}, {"hash", ""}, {"iterations", kIterations}, {"role", ""}};
    const bool ok = same(pbkdf2(password, rec.value("salt", ""), rec.value("iterations", kIterations)), rec.value("hash", "")) && known;
    std::lock_guard lock(st.mu);
    if (!ok) {
      const auto now = Clock::now();
      st.recent.push_back(now);
      add_failure(st.sources[source], kSourceFailures, now);
      if (known) {  // only real accounts are locked: other names cost a hash and the source's allowance
        prune(st.failures, now);
        add_failure(st.failures[name], kMaxFailures, now);
      }
      if (opt.log) opt.log("sign-in failed for '" + name + "'");
      return reply_json(res, 401, {{"error", "wrong user or password"}});
    }
    st.failures.erase(name);
    const std::string token = random_hex(32);
    st.sessions[token] = {name, rec.value("role", "viewer"), Clock::now() + std::chrono::hours(opt.session_hours)};
    res.set_header("Set-Cookie", "optum_session=" + token + cookie_flags + "; Max-Age=" + std::to_string(opt.session_hours * 3600));
    if (opt.log) opt.log("signed in: " + name + " (" + rec.value("role", "viewer") + ")");
    reply_json(res, 200, {{"user", name}, {"role", rec.value("role", "viewer")}});
  });

  svr.Post("/api/logout", [&](const httplib::Request& req, httplib::Response& res) {
    std::lock_guard lock(st.mu);
    st.sessions.erase(cookie(req, "optum_session"));
    res.set_header("Set-Cookie", "optum_session=" + cookie_flags + "; Max-Age=0");
    reply_json(res, 200, {{"signed_out", true}});
  });

  svr.Get("/api/me", [&](const httplib::Request& req, httplib::Response& res) {
    const auto s = session_of(req);
    if (!s) return reply_json(res, 401, {{"error", "sign in first"}});
    std::lock_guard lock(st.mu);
    reply_json(res, 200, {{"user", s->user}, {"role", s->role}, {"version", st.version}, {"error", st.error}});
  });

  svr.Get("/api/version", [&](const httplib::Request&, httplib::Response& res) {
    std::lock_guard lock(st.mu);
    reply_json(res, 200, {{"version", st.version}});
  });

  auto admin_only = [&](const httplib::Request& req, httplib::Response& res) {
    const auto s = session_of(req);
    if (s && s->role == "admin") return true;
    reply_json(res, 403, {{"error", "admins only"}});
    return false;
  };
  svr.Post("/api/admin/rebuild", [&](const httplib::Request& req, httplib::Response& res) {
    if (!admin_only(req, res)) return;
    rebuild(opt, st);
    std::lock_guard lock(st.mu);
    reply_json(res, st.error.empty() ? 200 : 500, {{"version", st.version}, {"error", st.error}});
  });
  svr.Post("/api/admin/reset-mock", [&](const httplib::Request& req, httplib::Response& res) {
    if (!admin_only(req, res)) return;
    std::lock_guard lock(st.mu);
    st.mock = ojson::parse(st.files.at("data.json"));
    reply_json(res, 200, {{"reset", true}});
  });

  svr.Get("/", [](const httplib::Request&, httplib::Response& res) {
    res.status = 302;
    res.set_header("Location", "/suite/");
  });
  svr.Get("/suite", [](const httplib::Request&, httplib::Response& res) {
    res.status = 302;
    res.set_header("Location", "/suite/");
  });
  svr.Get(R"(/suite/([A-Za-z0-9._-]*))", [&](const httplib::Request& req, httplib::Response& res) {
    const std::string name = req.matches[1].str().empty() ? "index.html" : req.matches[1].str();
    std::lock_guard lock(st.mu);
    const auto it = st.files.find(name);
    if (it == st.files.end()) return reply_json(res, 404, {{"error", "no such file in the suite"}});
    std::string body = it->second;
    if (name == "index.html") {
      const auto at = body.rfind("</body>");
      body.insert(at == std::string::npos ? body.size() : at, kServedBar);
    }
    res.set_header("Cache-Control", "no-store");
    res.set_content(body, content_type(name));
  });

  auto mock_route = [&](const httplib::Request& req, httplib::Response& res) { mock(st, req, res, "/" + req.matches[1].str()); };
  svr.Get(R"(/mock/(.*))", mock_route);
  svr.Post(R"(/mock/(.*))", mock_route);
  svr.Put(R"(/mock/(.*))", mock_route);
  svr.Patch(R"(/mock/(.*))", mock_route);

  // 127.0.0.1 only: the tunnel (cloudflared) connects locally; nothing listens on the network.
  const int port = opt.port == 0 ? svr.bind_to_any_port("127.0.0.1") : (svr.bind_to_port("127.0.0.1", opt.port) ? opt.port : -1);
  if (port < 0) {
    running = false;
    watcher.join();
    throw IrError("can't listen on 127.0.0.1:" + std::to_string(opt.port) + " (in use?)");
  }
  if (opt.log) opt.log("serving the builder's suite on http://127.0.0.1:" + std::to_string(port) + "/");
  const bool ok = svr.listen_after_bind();
  running = false;
  watcher.join();
  return ok ? 0 : 1;
}

}  // namespace optum
