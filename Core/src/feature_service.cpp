// optum feature-service: the template for a service built by people (generate.hpp).
#include <fstream>
#include <regex>
#include <sstream>

#include "optum/generate.hpp"
#include "optum/ir.hpp"

namespace optum {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using ojson = nlohmann::ordered_json;

// Text for a one-line comment in generated code: nothing that ends the line (a newline, a carriage
// return, a form feed, JavaScript's line and paragraph separators) or any other control character
// survives, so it can't escape the comment into code.
std::string one_line(const std::string& s) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x20 || c == 0x7f) {
      out += ' ';
    } else if (c == 0xE2 && i + 2 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0x80 &&
               (static_cast<unsigned char>(s[i + 2]) == 0xA8 || static_cast<unsigned char>(s[i + 2]) == 0xA9)) {
      out += ' ', i += 2;  // U+2028, U+2029
    } else if (c == 0xC2 && i + 1 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0x85) {
      out += ' ', i += 1;  // U+0085
    } else {
      out += s[i];
    }
  }
  return out;
}

// The name as a SQL identifier: - becomes _.
std::string ident(std::string s) {
  for (auto& c : s)
    if (c == '-') c = '_';
  return s;
}

}  // namespace

ojson feature_service(const FeatureServiceInputs& in) {
  static const std::regex ok_name(R"([a-z][a-z0-9_-]{0,62})");
  if (!std::regex_match(in.name, ok_name)) throw IrError("feature-service: a name is lower-case letters, digits, - and _ (\"" + in.name + "\")");
  if (in.language != "python" && in.language != "js") throw IrError("feature-service: python or js, not " + in.language);
  for (const auto& [sys, env] : in.systems)
    if (!std::regex_match(sys, ok_name) || env.empty()) throw IrError("feature-service: a system is name=ADDRESS_SETTING (\"" + sys + "=" + env + "\")");
  if (fs::exists(in.out) && !fs::is_empty(in.out)) throw IrError(in.out.string() + ": not empty: a template goes in a new folder");
  fs::create_directories(in.out / "migrations");
  const std::string why = in.why.empty() ? "(say what it's for: the request, as optum class-request classed it)" : one_line(in.why);
  const std::string actor = "feature:" + in.name;

  std::ostringstream code;
  if (in.language == "python") {
    std::string deps;
    for (const auto& [sys, env] : in.systems) deps += (deps.empty() ? "" : ", ") + json(sys).dump() + ": " + json(env).dump();
    code << "# Feature service: " << in.name << "\n"
         << "# " << why << "\n"
         << "# Built by people: no recorded workflow does this, so nothing was generated (docs/plans/polish-layer.md §4).\n"
         << "# On the platform standards (transactions, idempotency, audit) and the hooks; checked by optum gate.\n"
         << "import functools\nimport hashlib\nimport hmac\nimport http.server\nimport json\nimport os\nimport socket\nimport sys\nimport threading\nimport time\nimport urllib.parse\n\n"
         << "sys.path.insert(0, os.environ.get(\"OPTUM_PLATFORM\", \"/platform\"))\n"
         << "from optum_platform import ClaimLost, Platform  # noqa: E402  (the platform standards: transactions, idempotency, audit)\n\n"
         << "SERVICE = " << json(in.name).dump() << "\n"
         << "ACTOR = " << json(actor).dump() << "\n"
         << "PLATFORM = None  # connected at startup, once the trust check passes: importing this file does nothing\n"
         << "DEPENDENCIES = {" << deps << "}  # the kept systems it calls, by their address's setting\n"
         << hooks_python()
         << "# How an event is trusted, as the deployment says (nothing set: the service doesn't start):\n"
         << "#   EVENT_AUTH=hmac     each request carries X-Signature-Time (unix seconds) and X-Signature: sha256=<hex HMAC of\n"
         << "#                       \"<time>.<body>\" with EVENT_SECRET>, within 5 minutes (an old one replayed is refused)\n"
         << "#   EVENT_AUTH=gateway  only the peers in GATEWAY_ADDRESSES (the authenticating gateway in front of it) are heard\n"
         << "EVENT_AUTH = os.environ.get(\"EVENT_AUTH\", \"\")\n"
         << "EVENT_SECRET = os.environ.get(\"EVENT_SECRET\", \"\").encode()\n"
         << "GATEWAY = {a.strip() for a in os.environ.get(\"GATEWAY_ADDRESSES\", \"\").split(\",\") if a.strip()}\n"
         << "MAX_EVENT_BYTES = int(os.environ.get(\"MAX_EVENT_BYTES\", \"1048576\"))  # a bigger body is refused before it's read\n\n\n"
         << "def valid_id(v):\n"
         << "    \"\"\"An event's id: a non-empty string of at most 200 characters, no control characters (the same rule in\n"
         << "    the JavaScript template, so one payload gets one idempotency key in either).\"\"\"\n"
         << "    return isinstance(v, str) and 0 < len(v) <= 200 and all(ord(c) >= 32 and ord(c) != 127 for c in v)\n\n\n"
         << "def trust_problem():\n"
         << "    if EVENT_AUTH == \"hmac\":\n"
         << "        return \"\" if len(EVENT_SECRET) >= 32 else \"EVENT_SECRET: at least 32 bytes\"\n"
         << "    if EVENT_AUTH == \"gateway\":\n"
         << "        return \"\" if GATEWAY else \"GATEWAY_ADDRESSES: the gateway's addresses\"\n"
         << "    return \"EVENT_AUTH: hmac or gateway (how an event is trusted)\"\n\n\n"
         << "def trusted(handler, body):\n"
         << "    if trust_problem():\n        return False\n"
         << "    if EVENT_AUTH == \"gateway\":\n        return handler.client_address[0] in GATEWAY\n"
         << "    at, given = handler.headers.get(\"x-signature-time\", \"\"), handler.headers.get(\"x-signature\", \"\")\n"
         << "    if not at.isdigit() or abs(time.time() - int(at)) > 300:\n        return False\n"
         << "    want = \"sha256=\" + hmac.new(EVENT_SECRET, at.encode() + b\".\" + body, hashlib.sha256).hexdigest()\n"
         << "    return hmac.compare_digest(want, given)\n\n\n"
         << "def handle(event):\n"
         << "    \"\"\"The feature's work for one event: write it here, in a transaction, with what it changed in the audit.\"\"\"\n"
         << "    with PLATFORM.transaction(ACTOR) as tx:\n"
         << "        tx.audit(\"feature_event\", str(event.get(\"id\")), before=None, after={\"type\": event.get(\"type\")})\n"
         << "    return {\"handled\": str(event.get(\"id\"))}\n\n\n"
         << "class Handler(Hooks):\n"
         << "    def do_POST(self):\n"
         << "        if self.path != \"/events\":\n"
         << "            security_event(\"unknown_path\", method=\"POST\", path=self.path[:100], peer=self.client_address[0])\n"
         << "            return self.answer(404)\n"
         << "        length = self.headers.get(\"content-length\", \"\")\n"
         << "        if not length.isdigit():\n            return self.answer(411)\n"
         << "        if int(length) > MAX_EVENT_BYTES:\n"
         << "            security_event(\"oversized_event\", bytes=int(length), peer=self.client_address[0])\n            return self.answer(413)\n"
         << "        body = self.rfile.read(int(length))\n"
         << "        if not trusted(self, body):\n"
         << "            security_event(\"untrusted_event\", peer=self.client_address[0])\n            return self.answer(401)\n"
         << "        try:\n            event = json.loads(body)\n"
         << "        except ValueError:\n"
         << "            security_event(\"malformed_event\", peer=self.client_address[0])\n            return self.answer(400)\n"
         << "        if not isinstance(event, dict) or not valid_id(event.get(\"id\")):\n            return self.answer(400)\n"
         << "        try:\n            claim = PLATFORM.claim(\"event \" + event[\"id\"], ACTOR)  # each event's work done once\n"
         << "        except Exception as e:  # noqa: BLE001 (the database: the sender retries later)\n"
         << "            log_event(\"claim_failed\", error=type(e).__name__)\n            return self.answer(503)\n"
         << "        if claim.done:\n            count(\"cases\", \"duplicate\")\n            return self.answer(200)\n"
         << "        if claim.busy:\n            count(\"cases\", \"busy\")\n            return self.answer(409)\n"
         << "        try:\n            result = handle(event)\n"
         << "        except Exception as e:  # noqa: BLE001 (released, so the sender's retry can do it)\n"
         << "            claim.release(f\"{type(e).__name__}: {e}\")\n            count(\"cases\", \"failed\")\n"
         << "            log_event(\"case_failed\", case=str(event[\"id\"]), error=type(e).__name__)\n            return self.answer(500)\n"
         << "        try:\n            claim.finish(result)\n"
         << "        except ClaimLost:  # taken over (the lease ran out): the other worker's result stands\n"
         << "            count(\"cases\", \"claim_lost\")\n            return self.answer(409)\n"
         << "        count(\"cases\", \"handled\")\n"
         << "        log_event(\"case_handled\", case=str(event[\"id\"]))\n        return self.answer(200)\n\n\n"
         << "if __name__ == \"__main__\":\n"
         << "    if trust_problem():\n        sys.exit(f\"{SERVICE}: not started: {trust_problem()}\")\n"
         << "    # Only now the database: a service that won't start never connects or migrates.\n"
         << "    PLATFORM = Platform(os.environ[\"SERVICE_DSN\"], service=SERVICE,\n"
         << "                        migrations=os.path.join(os.path.dirname(os.path.abspath(__file__)), \"migrations\"))\n"
         << "    PLATFORM.migrate()\n"
         << "    port = int(os.environ.get(\"PORT\", \"7100\"))\n"
         << "    print(f\"{SERVICE} on :{port} (a feature service)\", flush=True)\n"
         << "    http.server.ThreadingHTTPServer((\"0.0.0.0\", port), Handler).serve_forever()\n";
    std::ofstream(in.out / "service.py") << code.str();
  } else {
    std::string deps;
    for (const auto& [sys, env] : in.systems) deps += (deps.empty() ? "" : ", ") + json(sys).dump() + ": process.env[" + json(env).dump() + "] || \"\"";
    code << "// Feature service: " << in.name << "\n"
         << "// " << why << "\n"
         << "// Built by people: no recorded workflow does this, so nothing was generated (docs/plans/polish-layer.md §4).\n"
         << "// On the platform standards (transactions, idempotency, audit) and the hooks; checked by optum gate.\n"
         << "\"use strict\";\n"
         << "const crypto = require(\"node:crypto\");\nconst http = require(\"node:http\");\nconst net = require(\"node:net\");\nconst path = require(\"node:path\");\n"
         << "const { ClaimLost, Platform } = require(process.env.OPTUM_PLATFORM_JS || \"/platform/optum_platform.js\");  // transactions, idempotency, audit\n\n"
         << "const SERVICE = " << json(in.name).dump() << ";\n"
         << "const ACTOR = " << json(actor).dump() << ";\n"
         << "let PLATFORM = null;\n"
         << "function platform() {\n"
         << "  if (!PLATFORM) PLATFORM = new Platform(new (require(\"pg\").Pool)({ connectionString: process.env.SERVICE_DSN }), { service: SERVICE });\n"
         << "  return PLATFORM;\n}\n"
         << "const DEPENDENCIES = { " << deps << " };  // the kept systems it calls, by address\n\n"
         << hooks_js()
         << "// How an event is trusted, as the deployment says (nothing set: the service doesn't start):\n"
         << "//   EVENT_AUTH=hmac     each request carries X-Signature-Time (unix seconds) and X-Signature: sha256=<hex HMAC of\n"
         << "//                       \"<time>.<body>\" with EVENT_SECRET>, within 5 minutes (an old one replayed is refused)\n"
         << "//   EVENT_AUTH=gateway  only the peers in GATEWAY_ADDRESSES (the authenticating gateway in front of it) are heard\n"
         << "const EVENT_AUTH = process.env.EVENT_AUTH || \"\";\n"
         << "const EVENT_SECRET = Buffer.from(process.env.EVENT_SECRET || \"\");\n"
         << "const GATEWAY = new Set((process.env.GATEWAY_ADDRESSES || \"\").split(\",\").map((a) => a.trim()).filter(Boolean));\n"
         << "const MAX_EVENT_BYTES = parseInt(process.env.MAX_EVENT_BYTES || \"1048576\", 10);  // a bigger body is refused before it's read\n"
         << "function trustProblem() {\n"
         << "  if (EVENT_AUTH === \"hmac\") return EVENT_SECRET.length >= 32 ? \"\" : \"EVENT_SECRET: at least 32 bytes\";\n"
         << "  if (EVENT_AUTH === \"gateway\") return GATEWAY.size ? \"\" : \"GATEWAY_ADDRESSES: the gateway's addresses\";\n"
         << "  return \"EVENT_AUTH: hmac or gateway (how an event is trusted)\";\n}\n"
         << "function trusted(req, body) {\n"
         << "  if (trustProblem()) return false;\n"
         << "  if (EVENT_AUTH === \"gateway\") return GATEWAY.has(String(req.socket.remoteAddress).replace(/^::ffff:/, \"\"));\n"
         << "  const at = String(req.headers[\"x-signature-time\"] || \"\"), given = Buffer.from(String(req.headers[\"x-signature\"] || \"\"));\n"
         << "  if (!/^\\d+$/.test(at) || Math.abs(Date.now() / 1000 - parseInt(at, 10)) > 300) return false;\n"
         << "  const want = Buffer.from(\"sha256=\" + crypto.createHmac(\"sha256\", EVENT_SECRET).update(at + \".\").update(body).digest(\"hex\"));\n"
         << "  return want.length === given.length && crypto.timingSafeEqual(want, given);\n}\n\n"
         << "// The feature's work for one event: write it here, in a transaction, with what it changed in the audit.\n"
         << "async function handle(event) {\n"
         << "  await platform().transaction(ACTOR, (tx) => tx.audit(\"feature_event\", String(event.id), null, { type: event.type }));\n"
         << "  return { handled: String(event.id) };\n}\n\n"
         << "const server = http.createServer(async (req, res) => {\n"
         << "  try {\n    if (await hook(req, res)) return;\n  } catch (e) {  // a hook's check failing (the database down): a 503, not a crash\n"
         << "    if (!res.headersSent) res.writeHead(503).end();\n    return;\n  }\n"
         << "  if (req.method !== \"POST\" || req.url !== \"/events\") {\n"
         << "    securityEvent(\"unknown_path\", { method: req.method, path: String(req.url).slice(0, 100), peer: req.socket.remoteAddress });\n"
         << "    res.writeHead(404).end();\n    return;\n  }\n"
         << "  if (parseInt(req.headers[\"content-length\"] || \"0\", 10) > MAX_EVENT_BYTES) {\n"
         << "    securityEvent(\"oversized_event\", { bytes: parseInt(req.headers[\"content-length\"], 10), peer: req.socket.remoteAddress });\n"
         << "    res.writeHead(413, { connection: \"close\" }).end();\n    req.destroy();\n    return;\n  }\n"
         << "  const chunks = [];\n  let size = 0;\n"
         << "  req.on(\"data\", (c) => {\n    size += c.length;\n"
         << "    if (size > MAX_EVENT_BYTES) {  // no length said, or a false one: stopped at the limit\n"
         << "      securityEvent(\"oversized_event\", { bytes: size, peer: req.socket.remoteAddress });\n"
         << "      res.writeHead(413, { connection: \"close\" }).end();\n      req.destroy();\n    } else chunks.push(c);\n  });\n"
         << "  // One error boundary for everything after the body arrives: a rejected claim or a database outage is\n"
         << "  // a 503 for this request, never an unhandled rejection that takes the whole service down.\n"
         << "  req.on(\"end\", () => handleEvent(req, res, size, chunks).catch((e) => {\n"
         << "    logEvent(\"event_failed\", { error: e && e.name });\n"
         << "    if (!res.headersSent) res.writeHead(503).end();\n"
         << "  }));\n});\n\n"
         << "// An event's id: a non-empty string of at most 200 characters, no control characters (as in Python).\n"
         << "function validId(v) {\n"
         << "  return typeof v === \"string\" && v.length > 0 && v.length <= 200 && !/[\\u0000-\\u001f\\u007f]/.test(v);\n}\n\n"
         << "async function handleEvent(req, res, size, chunks) {\n"
         << "    if (size > MAX_EVENT_BYTES) return;\n"
         << "    const body = Buffer.concat(chunks);\n"
         << "    if (!trusted(req, body)) {\n"
         << "      securityEvent(\"untrusted_event\", { peer: req.socket.remoteAddress });\n      res.writeHead(401).end();\n      return;\n    }\n"
         << "    let event;\n    try {\n      event = JSON.parse(body.toString(\"utf8\"));\n    } catch (e) {\n"
         << "      securityEvent(\"malformed_event\", { peer: req.socket.remoteAddress });\n      res.writeHead(400).end();\n      return;\n    }\n"
         << "    if (!event || typeof event !== \"object\" || !validId(event.id)) {\n      res.writeHead(400).end();\n      return;\n    }\n"
         << "    const claim = await platform().claim(\"event \" + event.id, ACTOR);  // each event's work done once\n"
         << "    if (claim.done) {\n      count(\"cases\", \"duplicate\");\n      res.writeHead(200).end();\n      return;\n    }\n"
         << "    if (claim.busy) {\n      count(\"cases\", \"busy\");\n      res.writeHead(409).end();\n      return;\n    }\n"
         << "    try {\n      await claim.finish(await handle(event));\n      count(\"cases\", \"handled\");\n"
         << "      logEvent(\"case_handled\", { case: String(event.id) });\n      res.writeHead(200).end();\n"
         << "    } catch (e) {\n"
         << "      if (e instanceof ClaimLost) {  // taken over (the lease ran out): the other worker's result stands\n"
         << "        count(\"cases\", \"claim_lost\");\n        res.writeHead(409).end();\n        return;\n      }\n"
         << "      await claim.release(`${e.name}: ${e.message}`);\n      count(\"cases\", \"failed\");\n"
         << "      logEvent(\"case_failed\", { case: String(event.id), error: e && e.name });\n      res.writeHead(500).end();\n    }\n"
         << "}\n\n"
         << "module.exports = { handle, server, metricsText, readiness };\n\n"
         << "if (require.main === module) {\n"
         << "  if (trustProblem()) {\n    console.error(`${SERVICE}: not started: ${trustProblem()}`);\n    process.exit(1);\n  }\n"
         << "  platform().migrate(path.join(__dirname, \"migrations\")).then(() => {\n"
         << "    const port = parseInt(process.env.PORT || \"7100\", 10);\n"
         << "    console.log(`${SERVICE} on :${port} (a feature service)`);\n"
         << "    server.listen(port);\n"
         << "  }, (e) => {\n    console.error(`${SERVICE}: not started: the migrations failed: ${e && e.message}`);\n    process.exit(1);\n  });\n}\n";
    std::ofstream(in.out / "service.js") << code.str();
  }
  std::ofstream(in.out / "migrations" / "0001_feature.up.sql")
      << "-- The feature's own tables. Every migration has its way down (0001_feature.down.sql).\n"
      << "create table " << ident(in.name) << "_items (\n  id bigserial primary key,\n  at timestamptz not null default now()\n);\n";
  std::ofstream(in.out / "migrations" / "0001_feature.down.sql") << "drop table " << ident(in.name) << "_items;\n";
  ojson feature = {{"feature_service", in.name}, {"language", in.language}, {"why", why}, {"built_by", "people"},
                   {"priced", "as an attached service, apart from the like-for-like numbers (docs/plans/engagement.md §12)"},
                   {"systems", ojson::object()}};
  for (const auto& [sys, env] : in.systems) feature["systems"][sys] = env;
  std::ofstream(in.out / "feature.json") << feature.dump(1) << "\n";
  std::ofstream(in.out / "README.md")
      << "# " << in.name << " (a feature service)\n\n" << why << "\n\n"
      << "No recorded workflow does this, so it's built by people, on the same standards as the generated services:\n\n"
      << "- **transactions, idempotency and audit** through the platform: each event claimed once, each change audited;\n"
      << "- **hooks:** `GET /health`, `GET /ready` (the store and each kept system checked), `GET /metrics`, JSON log lines\n"
      << "  with ids only, security events for unknown paths and malformed events;\n"
      << "- **migrations** with their way down;\n"
      << "- **secrets from the environment,** never the code (`SERVICE_DSN`, and each system's address setting);\n"
      << "- **events trusted one declared way,** or it doesn't start: `EVENT_AUTH=hmac` (`EVENT_SECRET` signs each body with\n"
      << "  its time; five minutes' grace) or `EVENT_AUTH=gateway` (`GATEWAY_ADDRESSES`: only the authenticating gateway is\n"
      << "  heard). The customer sets them: the template creates no secret. Bodies over `MAX_EVENT_BYTES` (1 MB) are refused\n"
      << "  before they're read.\n\n"
      << "Before it runs: `optum gate .` (the standards, hooks, secrets, security and syntax checks).\n";
  return {{"feature_service", in.name}, {"language", in.language}, {"out", in.out.string()},
          {"files", in.language == "python" ? ojson::array({"service.py", "migrations/0001_feature.up.sql", "migrations/0001_feature.down.sql", "feature.json", "README.md"})
                                            : ojson::array({"service.js", "migrations/0001_feature.up.sql", "migrations/0001_feature.down.sql", "feature.json", "README.md"})},
          {"next", "write the feature in handle(); optum gate checks it"}};
}

}  // namespace optum
