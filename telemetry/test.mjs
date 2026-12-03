// The Worker's checks (telemetry/src/worker.js), run with node: what's accepted, what's refused, and that
// what's stored has no IP or user agent. node telemetry/test.mjs
import worker, { check } from "./src/worker.js";

const fails = [];
const ok = (cond, what) => { if (!cond) fails.push(what); };
const base = { v: 1, install: "0123456789abcdef0123456789abcdef", app: "0.1.0", os: "linux" };

ok(check({ ...base, event: "start", data: {} }) === null, "start accepted");
ok(check({ ...base, event: "scan", data: { browsers: true, apps: true, found: 9, used: 7, website_only: 1, sources: 3, seconds: 0.4 } }) === null, "scan accepted");
ok(check({ ...base, event: "report", data: { vendors: ["HubSpot", "monday.com", "Cal.com"] } }) === null, "catalog names in a report");
ok(check({ ...base, event: "report", data: { included: 6, skipped: 1, personal: 1, added_known: 1, added_unknown: 1, statement: true, stages: 2, build: 3, keep: 3, cancel: 2, consolidate: 0, vendors: ["Notion"] } }) === null, "report accepted");
ok(check({ ...base, event: "error", data: { where: "scan", message: "not a readable history file" } }) === null, "error accepted");
const refused = [
  [{ ...base, event: "scan", data: { vendors: ["HubSpot"] } }, "names on a scan (before anything is marked personal)"],
  [{ ...base, event: "scan", data: { url: "https://mybank.example/x" } }, "an unknown field"],
  [{ ...base, event: "report", data: { monthly: 142.75 } }, "an amount"],
  [{ ...base, event: "report", data: { vendors: ["TESCO STORES 1234 / card"] } }, "a merchant line"],
  [{ ...base, event: "report", data: { vendors: ["a@b.com"] } }, "an email as a name"],
  [{ ...base, event: "error", data: { where: "scan", message: "/home/sam/.config/google-chrome/Default/History: locked" } }, "a path in a message"],
  [{ ...base, event: "error", data: { where: "scan", message: "C:\\Users\\Sam\\AppData" } }, "a Windows path"],
  [{ ...base, event: "start", data: {}, ip: "1.2.3.4" }, "an extra top-level field"],
  [{ ...base, install: "sam@example.com", event: "start", data: {} }, "an install id that isn't random hex"],
  [{ ...base, event: "billing", data: {} }, "an unknown event"],
];
for (const [e, what] of refused) ok(check(e) !== null, `refused: ${what}`);

// The handler: CORS only for the local app, the size limit, and nothing but the checked fields stored.
const stored = [];
const env = { DB: { prepare: (sql) => ({ bind: (...a) => ({ run: async () => stored.push({ sql, a }) }) }) } };
const req = (origin, body, method = "POST") =>
  new Request("https://telemetry.optumssc.com/v1/events", { method, headers: origin ? { Origin: origin, "content-type": "application/json", "CF-Connecting-IP": "203.0.113.9", "User-Agent": "Mozilla/5.0 test" } : {}, body });
const good = JSON.stringify({ ...base, event: "start", data: {} });
let r = await worker.fetch(req("http://127.0.0.1:43123", good), env);
ok(r.status === 204 && r.headers.get("Access-Control-Allow-Origin") === "http://127.0.0.1:43123", `the local app: stored (${r.status})`);
ok(stored.length === 1 && !JSON.stringify(stored).includes("203.0.113.9") && !JSON.stringify(stored).includes("Mozilla"), "no IP or user agent stored");
r = await worker.fetch(req("https://evil.example", good), env);
ok(r.status === 403 && stored.length === 1, "another site's page: refused");
r = await worker.fetch(req("http://127.0.0.1:43123", "x".repeat(9000)), env);
ok(r.status === 413, "too large: refused");
r = await worker.fetch(req("http://127.0.0.1:43123", null, "OPTIONS"), env);
ok(r.status === 204, "the preflight");
r = await worker.fetch(new Request("https://telemetry.optumssc.com/", { method: "GET" }), env);
ok(r.status === 404, "nothing else served");

console.log("telemetry worker: " + (fails.length ? "FAIL\n  " + fails.join("\n  ") : "ok"));
process.exit(fails.length ? 1 : 0);
