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
  const std::string why = in.why.empty() ? "(say what it's for: the request, as optum class-request classed it)" : in.why;
  const std::string actor = "feature:" + in.name;

  std::ostringstream code;
  if (in.language == "python") {
    std::string deps;
    for (const auto& [sys, env] : in.systems) deps += (deps.empty() ? "" : ", ") + json(sys).dump() + ": " + json(env).dump();
    code << "# Feature service: " << in.name << "\n"
         << "# " << why << "\n"
         << "# Built by people: no recorded workflow does this, so nothing was generated (docs/plans/polish-layer.md §4).\n"
         << "# On the platform standards (transactions, idempotency, audit) and the hooks; checked by optum gate.\n"
         << "import functools\nimport http.server\nimport json\nimport os\nimport socket\nimport sys\nimport threading\nimport time\nimport urllib.parse\n\n"
         << "sys.path.insert(0, os.environ.get(\"OPTUM_PLATFORM\", \"/platform\"))\n"
         << "from optum_platform import ClaimLost, Platform  # noqa: E402  (the platform standards: transactions, idempotency, audit)\n\n"
         << "SERVICE = " << json(in.name).dump() << "\n"
         << "ACTOR = " << json(actor).dump() << "\n"
         << "PLATFORM = Platform(os.environ[\"SERVICE_DSN\"], service=SERVICE,\n"
         << "                    migrations=os.path.join(os.path.dirname(os.path.abspath(__file__)), \"migrations\"))\n"
         << "PLATFORM.migrate()\n"
         << "DEPENDENCIES = {" << deps << "}  # the kept systems it calls, by their address's setting\n"
         << hooks_python()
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
         << "        try:\n            event = json.loads(self.rfile.read(int(self.headers.get(\"content-length\", 0))))\n"
         << "        except ValueError:\n"
         << "            security_event(\"malformed_event\", peer=self.client_address[0])\n            return self.answer(400)\n"
         << "        if not isinstance(event, dict) or \"id\" not in event:\n            return self.answer(400)\n"
         << "        claim = PLATFORM.claim(\"event \" + str(event[\"id\"]), ACTOR)  # each event's work done once\n"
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
         << "const http = require(\"node:http\");\nconst net = require(\"node:net\");\nconst path = require(\"node:path\");\n"
         << "const { ClaimLost, Platform } = require(process.env.OPTUM_PLATFORM_JS || \"/platform/optum_platform.js\");  // transactions, idempotency, audit\n\n"
         << "const SERVICE = " << json(in.name).dump() << ";\n"
         << "const ACTOR = " << json(actor).dump() << ";\n"
         << "let PLATFORM = null;\n"
         << "function platform() {\n"
         << "  if (!PLATFORM) PLATFORM = new Platform(new (require(\"pg\").Pool)({ connectionString: process.env.SERVICE_DSN }), { service: SERVICE });\n"
         << "  return PLATFORM;\n}\n"
         << "const DEPENDENCIES = { " << deps << " };  // the kept systems it calls, by address\n\n"
         << hooks_js()
         << "// The feature's work for one event: write it here, in a transaction, with what it changed in the audit.\n"
         << "async function handle(event) {\n"
         << "  await platform().transaction(ACTOR, (tx) => tx.audit(\"feature_event\", String(event.id), null, { type: event.type }));\n"
         << "  return { handled: String(event.id) };\n}\n\n"
         << "const server = http.createServer(async (req, res) => {\n"
         << "  if (await hook(req, res)) return;\n"
         << "  if (req.method !== \"POST\" || req.url !== \"/events\") {\n"
         << "    securityEvent(\"unknown_path\", { method: req.method, path: String(req.url).slice(0, 100), peer: req.socket.remoteAddress });\n"
         << "    res.writeHead(404).end();\n    return;\n  }\n"
         << "  let data = \"\";\n  req.on(\"data\", (c) => (data += c));\n"
         << "  req.on(\"end\", async () => {\n"
         << "    let event;\n    try {\n      event = JSON.parse(data);\n    } catch (e) {\n"
         << "      securityEvent(\"malformed_event\", { peer: req.socket.remoteAddress });\n      res.writeHead(400).end();\n      return;\n    }\n"
         << "    if (!event || event.id === undefined) {\n      res.writeHead(400).end();\n      return;\n    }\n"
         << "    const claim = await platform().claim(\"event \" + String(event.id), ACTOR);  // each event's work done once\n"
         << "    if (claim.done) {\n      count(\"cases\", \"duplicate\");\n      res.writeHead(200).end();\n      return;\n    }\n"
         << "    if (claim.busy) {\n      count(\"cases\", \"busy\");\n      res.writeHead(409).end();\n      return;\n    }\n"
         << "    try {\n      await claim.finish(await handle(event));\n      count(\"cases\", \"handled\");\n"
         << "      logEvent(\"case_handled\", { case: String(event.id) });\n      res.writeHead(200).end();\n"
         << "    } catch (e) {\n"
         << "      if (e instanceof ClaimLost) {  // taken over (the lease ran out): the other worker's result stands\n"
         << "        count(\"cases\", \"claim_lost\");\n        res.writeHead(409).end();\n        return;\n      }\n"
         << "      await claim.release(`${e.name}: ${e.message}`);\n      count(\"cases\", \"failed\");\n"
         << "      logEvent(\"case_failed\", { case: String(event.id), error: e && e.name });\n      res.writeHead(500).end();\n    }\n"
         << "  });\n});\n\n"
         << "module.exports = { handle, server, metricsText, readiness };\n\n"
         << "if (require.main === module) {\n"
         << "  platform().migrate(path.join(__dirname, \"migrations\")).then(() => {\n"
         << "    const port = parseInt(process.env.PORT || \"7100\", 10);\n"
         << "    console.log(`${SERVICE} on :${port} (a feature service)`);\n"
         << "    server.listen(port);\n  });\n}\n";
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
      << "- **secrets from the environment,** never the code (`SERVICE_DSN`, and each system's address setting).\n\n"
      << "Before it runs: `optum gate .` (the standards, hooks, secrets, security and syntax checks).\n";
  return {{"feature_service", in.name}, {"language", in.language}, {"out", in.out.string()},
          {"files", in.language == "python" ? ojson::array({"service.py", "migrations/0001_feature.up.sql", "migrations/0001_feature.down.sql", "feature.json", "README.md"})
                                            : ojson::array({"service.js", "migrations/0001_feature.up.sql", "migrations/0001_feature.down.sql", "feature.json", "README.md"})},
          {"next", "write the feature in handle(); optum gate checks it"}};
}

}  // namespace optum
