// Optum Audit beta telemetry: receives the events the app sends (only if the tester said yes), checks every
// field against the list below, and stores them in D1 without an IP address or user agent. Anything not on
// the list is refused, so the promise made to testers ("never personal information, never billing") holds
// here as well as in the app. A daily cron deletes events older than 90 days.

const MAX_BODY = 8192;
const KEEP_DAYS = 90;
const NAME = /^[A-Za-z0-9 .&+'()-]{1,60}$/;  // a catalog tool's name
const TEXT = /^[A-Za-z0-9 .,:;()'_+-]{0,200}$/;  // an error's message: no paths, slashes or addresses
const int = (v) => Number.isInteger(v) && v >= 0 && v <= 1e6;
const bool = (v) => typeof v === "boolean";
const secs = (v) => typeof v === "number" && v >= 0 && v <= 86400;
const names = (v) => Array.isArray(v) && v.length <= 250 && v.every((x) => typeof x === "string" && NAME.test(x));

// Each event's fields and their checks. A field not listed is refused.
const EVENTS = {
  start: {},
  scan: { browsers: bool, apps: bool, found: int, used: int, website_only: int, sources: int, seconds: secs },  // counts only: no names
  report: {
    included: int, skipped: int, personal: int, added_known: int, added_unknown: int, statement: bool, stages: int,
    build: int, keep: int, cancel: int, consolidate: int, vendors: names,
  },
  error: { where: (v) => typeof v === "string" && /^[a-z_]{1,40}$/.test(v), message: (v) => typeof v === "string" && TEXT.test(v) },
  forget: {},
};

export function check(e) {
  if (!e || typeof e !== "object" || Array.isArray(e)) return "not an object";
  const top = ["v", "install", "app", "os", "event", "data"];
  for (const k of Object.keys(e)) if (!top.includes(k)) return `unknown field ${k}`;
  if (e.v !== 1) return "version";
  if (typeof e.install !== "string" || !/^[0-9a-f]{32}$/.test(e.install)) return "install";
  if (typeof e.app !== "string" || !/^\d+\.\d+\.\d+$/.test(e.app)) return "app";
  if (!["linux", "windows", "macos"].includes(e.os)) return "os";
  const spec = EVENTS[e.event];
  if (!spec) return "event";
  const d = e.data;
  if (!d || typeof d !== "object" || Array.isArray(d)) return "data";
  for (const [k, v] of Object.entries(d)) {
    if (!spec[k]) return `unknown data field ${k}`;
    if (!spec[k](v)) return `bad ${k}`;
  }
  return null;
}

function cors(origin) {
  // Only the app's own page, served from this computer, sends events.
  const ok = typeof origin === "string" && /^http:\/\/(127\.0\.0\.1|localhost):\d{1,5}$/.test(origin);
  return ok ? { "Access-Control-Allow-Origin": origin, "Access-Control-Allow-Methods": "POST", "Access-Control-Allow-Headers": "content-type",
                "Access-Control-Max-Age": "86400", Vary: "Origin" } : null;
}

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    const h = cors(request.headers.get("Origin"));
    if (url.pathname !== "/v1/events") return new Response("not found", { status: 404 });
    if (request.method === "OPTIONS") return new Response(null, { status: h ? 204 : 403, headers: h || {} });
    if (request.method !== "POST" || !h) return new Response("refused", { status: 403 });
    const body = await request.text();
    if (body.length > MAX_BODY) return new Response("too large", { status: 413, headers: h });
    let e;
    try { e = JSON.parse(body); } catch { return new Response("not JSON", { status: 400, headers: h }); }
    const problem = check(e);
    if (problem) return new Response(`refused: ${problem}`, { status: 400, headers: h });
    const received = new Date().toISOString().slice(0, 16) + "Z";
    await env.DB.prepare("INSERT INTO events (received, install, app, os, event, data) VALUES (?, ?, ?, ?, ?, ?)")
      .bind(received, e.install, e.app, e.os, e.event, JSON.stringify(e.data)).run();
    return new Response(null, { status: 204, headers: h });
  },
  async scheduled(_event, env) {
    const cutoff = new Date(Date.now() - KEEP_DAYS * 86400e3).toISOString();
    await env.DB.prepare("DELETE FROM events WHERE received < ?").bind(cutoff).run();
  },
};
