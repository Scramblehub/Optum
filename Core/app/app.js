// Optum Audit, the local app. Talks only to the Optum process on this computer (127.0.0.1), with the
// token it was opened with; nothing goes anywhere else.
"use strict";

const token = (() => {
  const params = new URLSearchParams(location.hash.slice(1));
  const fromHash = params.get("t");
  if (fromHash) {
    sessionStorage.setItem("optum-token", fromHash);
    // The token out of the address bar; a view to open with (&v=settings) kept as the route.
    history.replaceState(null, "", location.pathname + (params.get("v") ? "#/" + params.get("v") : ""));
  }
  return sessionStorage.getItem("optum-token") || "";
})();

const $ = (s) => document.querySelector(s);
let state = null;

async function api(path, { method = "GET", body, raw } = {}) {
  const headers = { "X-Optum-Token": token };
  if (body !== undefined && !raw) headers["Content-Type"] = "application/json";
  const r = await fetch(path, { method, headers, body: raw ? body : body === undefined ? undefined : JSON.stringify(body) });
  if (!r.ok) {
    let msg = `${r.status}`;
    try { msg = (await r.json()).error || msg; } catch (e) { /* not JSON */ }
    throw new Error(msg);
  }
  return r;
}
const json = async (path, opts) => (await api(path, opts)).json();

function showError(e) {
  const el = $("#error");
  el.textContent = e ? `Something went wrong: ${e.message || e}` : "";
  el.hidden = !e;
}

// The frame: one view at a time, chosen in the sidebar; the address keeps it (#/audit) across reloads.
const VIEWS = ["dashboard", "audit", "findings", "plans", "safety", "scene", "flows", "proposal", "develop", "data", "settings"];
function go(view) {
  if (!VIEWS.includes(view)) view = state && state.scanned ? "dashboard" : "audit";
  document.querySelectorAll(".view").forEach((v) => { v.hidden = v.dataset.view !== view; });
  document.querySelectorAll("[data-go]").forEach((a) => {
    if (a.dataset.go === view) a.setAttribute("aria-current", "page");
    else a.removeAttribute("aria-current");
  });
  if (location.hash !== "#/" + view) history.replaceState(null, "", "#/" + view);
  if (view === "dashboard") renderDashboard();
  if (view === "settings") renderSettings();
  if (view === "audit") renderTools();
  window.scrollTo(0, 0);
}

function money(x, cur) {
  try { return new Intl.NumberFormat(undefined, { style: "currency", currency: cur || "GBP", maximumFractionDigits: 0 }).format(x); }
  catch (e) { return String(Math.round(x)); }
}

// The numbers so far. Starts with the Audit's; fills in as the Workshop produces more.
function renderDashboard() {
  const tools = state.tools || [], included = tools.filter((t) => t.decision === "include");
  const used = tools.filter((t) => t.used && !t.added).length, idle = tools.filter((t) => !t.used && !t.added).length;
  const rep = state.report && typeof state.report === "object" ? state.report : null;
  const tiles = [
    ["Tools found", state.scanned ? String(tools.filter((t) => !t.added).length) : "–", state.scanned ? `${used} in use, ${idle} only visited or idle` : "not looked yet"],
    ["In your audit", String(included.length), `${tools.filter((t) => t.decision === "exclude").length} skipped, ${tools.filter((t) => t.decision === "personal").length} personal`],
    ["Statements", String((state.statements || []).length), (state.statements || []).length ? "prices from your own statements" : "add one for prices and savings"],
  ];
  const f = rep && rep.figures;
  if (f && f.monthly_spend) tiles.push(["You pay a month", money(f.monthly_spend, f.currency), "for the tools in your audit, from your statements"]);
  if (f && f.saving_monthly) tiles.push(["Save by cancelling or merging", money(f.saving_monthly, f.currency) + " a month", "each tool counted once"]);
  if (f && f.build_saving_monthly) tiles.push(["Save by building", money(f.build_saving_monthly, f.currency) + " a month", "before your own hosting and time"]);
  const box = $("#dash-tiles");
  box.replaceChildren();
  for (const [label, value, sub] of tiles) {
    const d = document.createElement("div");
    d.className = "tile";
    const v = document.createElement("strong"), l = document.createElement("span"), s = document.createElement("small");
    v.textContent = value; l.textContent = label; s.textContent = sub;
    d.append(l, v, s);
    box.append(d);
  }
  $("#dash-lead").textContent = state.scanned
    ? "What Optum knows so far, from your audit. Findings, plans and savings measured after a change will join it here."
    : "Nothing here yet: start your audit, and what Optum finds will show up here.";
  $("#dash-go").textContent = state.scanned ? "Back to your audit" : "Start your audit";
}

function renderSettings() {
  $("#data-dir").textContent = state.data_dir || "";
  renderConsent();
  renderUpdates();
}

async function forgetAll(button) {
  if (!confirm("Delete everything Optum saved on this computer: your choices, statements and reports?")) return;
  await busy(button, async () => {
    state = await json("/api/forget", { method: "POST", body: {} });
    renderConsent();
    show("start");
    go("audit");
  });
}

function show(step) {
  for (const s of ["start", "review", "costs", "results"]) $("#" + s).hidden = s !== step;
  const order = ["start", "review", "costs", "results"];
  document.querySelectorAll(".progress li").forEach((li) => {
    const i = order.indexOf(li.dataset.step), at = order.indexOf(step);
    li.className = i === at ? "on" : i < at ? "done" : "";
  });
  window.scrollTo(0, 0);
}

async function busy(button, work) {
  showError(null);
  button.disabled = true;
  try { await work(); } catch (e) { showError(e); } finally { button.disabled = false; relay(); }
}

// ---------------------------------------------------------------------------- beta usage data

// Optum builds each event (counts and known tools' names, nothing personal); this only passes it on,
// and only when the person said yes. A failure to send is ignored: it never gets in the way.
async function relay() {
  try {
    const box = await json("/api/telemetry/outbox");
    for (const e of box.events || [])
      if (box.url) fetch(box.url, { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(e), keepalive: true }).catch(() => {});
  } catch (e) { /* never in the way */ }
}

// "0.10.1" > "0.9.3": numbers compared part by part.
function newer(a, b) {
  const x = String(a).split(".").map(Number), y = String(b).split(".").map(Number);
  for (let i = 0; i < Math.max(x.length, y.length); i++) if ((x[i] || 0) !== (y[i] || 0)) return (x[i] || 0) > (y[i] || 0);
  return false;
}

// New versions: asked once; when yes, the site's latest.json is read (a public file, nothing sent with it).
async function renderUpdates() {
  $("#version").textContent = state.version ? `Version ${state.version}.` : "";
  const asked = state.updates === true || state.updates === false;
  $("#updates-ask").hidden = !state.updates_possible || asked;
  const s = $("#updates-setting");
  s.replaceChildren();
  if (state.updates_possible && asked) {
    s.append(document.createTextNode(state.updates ? " New-version check: on. " : " New-version check: off. "));
    const a = Object.assign(document.createElement("a"), { href: "#", textContent: state.updates ? "Turn it off" : "Turn it on" });
    a.addEventListener("click", (e) => {
      e.preventDefault();
      json("/api/updates", { method: "POST", body: { check: !state.updates } }).then((s2) => { state = s2; renderUpdates(); }, showError);
    });
    s.append(a);
  }
  $("#update").hidden = true;
  if (!state.update_url) return;
  try {
    const r = await fetch(state.update_url, { cache: "no-store" });
    const latest = await r.json();
    if (!latest || !newer(latest.version, state.version)) return;
    const notes = Array.isArray(latest.notes) && latest.notes.length ? " What's new: " + latest.notes.join(" ") : "";
    $("#update-text").textContent = `Optum Audit ${latest.version} is out (you have ${state.version}).${notes}`;
    $("#update").hidden = false;
  } catch (e) { /* offline, or the site unreachable: say nothing */ }
}

function renderConsent() {
  const asked = state.telemetry !== null && state.telemetry !== undefined;
  $("#consent").hidden = asked || !state.telemetry_possible;  // a build that never sends doesn't ask
  const s = $("#usage-setting");
  s.replaceChildren();
  if (!state.telemetry_possible) { s.textContent = "This copy of Optum never sends usage data."; return; }
  if (!asked) return;
  s.append(document.createTextNode(state.telemetry ? " Anonymous usage data: on. " : " Anonymous usage data: off. "));
  const a = Object.assign(document.createElement("a"), { href: "#", textContent: state.telemetry ? "Turn it off" : "Turn it on" });
  a.addEventListener("click", (e) => {
    e.preventDefault();
    json("/api/telemetry", { method: "POST", body: { consent: !state.telemetry } }).then((s2) => { state = s2; renderConsent(); relay(); }, showError);
  });
  s.append(a);
}

// ---------------------------------------------------------------------------- your tools

const PATH_WORDS = { build: "you could build it", keep: "keep it", consolidate: "one of several", decide: "" };

function renderTools() {
  const list = $("#tools");
  list.replaceChildren();
  const tools = state.tools;
  const found = tools.filter((t) => !t.added).length;
  const history = (state.sources || []).filter((s) => s.kind === "browser history");
  const read = history.filter((s) => s.ok).map((s) => s.browser);
  let lead = found
    ? `Optum found ${found} tool${found === 1 ? "" : "s"} on this computer. Include the ones you use for work, skip the rest. Anything you mark personal is never asked about again.`
    : "Optum didn't find any known business tools here. Add the tools you use or pay for below.";
  if (history.length && !read.length)
    lead += " Note: Optum couldn't find your browser history. It looks for Chrome, Edge, Brave, Vivaldi, Opera, Firefox, LibreWolf, Zen and Floorp in their usual places; if you use another browser, add your tools by hand.";
  else if (read.length)
    lead += ` Read: ${[...new Set(read)].join(", ")} history.`;
  $("#review-lead").textContent = lead;
  for (const t of tools) {
    const li = document.createElement("li");
    li.className = "tool " + (t.decision || "") + (t.website_only ? " website-only" : "");
    const h = document.createElement("h3");
    h.textContent = t.vendor;
    if (PATH_WORDS[t.path]) {
      const p = document.createElement("span");
      p.className = "path";
      p.textContent = PATH_WORDS[t.path];
      h.append(p);
    }
    const meta = document.createElement("div");
    meta.className = "meta";
    meta.textContent = (t.category ? t.category + ". " : "") + (t.added ? "Added by you." : t.evidence || "");
    const ask = document.createElement("div");
    ask.className = "ask";
    for (const [d, label] of [["include", "Include"], ["exclude", "Skip"], ["personal", "Personal"]]) {
      const b = document.createElement("button");
      b.type = "button";
      b.textContent = label;
      b.setAttribute("aria-pressed", String(t.decision === d));
      b.addEventListener("click", () => busy(b, async () => {
        state = await json("/api/decide", { method: "POST", body: { vendor: t.vendor, decision: d } });
        renderTools();
      }));
      ask.append(b);
    }
    li.append(h, ask, meta);
    // The person's own AI's suggestion (optum-audit mcp): shown with its reason; only the person decides.
    const p = t.proposal;
    if (p && p.decision !== t.decision) {
      const words = { include: "include it", exclude: "skip it", personal: "mark it personal" };
      const ai = document.createElement("div");
      ai.className = "ai-suggestion";
      ai.textContent = `Your AI suggests: ${words[p.decision] || p.decision}. ${p.reason || ""}` + (t.sensitive ? " (This one involves money, people or security: worth a second look.)" : "");
      const ok = document.createElement("button");
      ok.type = "button";
      ok.textContent = "Accept";
      ok.addEventListener("click", () => busy(ok, async () => {
        state = await json("/api/decide", { method: "POST", body: { vendor: t.vendor, decision: p.decision, by: "ai" } });
        renderTools();
      }));
      ai.append(" ", ok);
      li.append(ai);
    } else if (t.decided_by) {
      const by = document.createElement("div");
      by.className = "ai-suggestion done";
      by.textContent = "Decided by " + t.decided_by + ".";
      li.append(by);
    }
    list.append(li);
  }
  const decided = tools.filter((t) => t.decision).length, included = tools.filter((t) => t.decision === "include").length;
  $("#decided").textContent = `${included} included, ${decided} of ${tools.length} decided`;
  const dl = $("#catalog");
  dl.replaceChildren(...state.catalog.map((n) => Object.assign(document.createElement("option"), { value: n })));
}

// ---------------------------------------------------------------------------- costs

function renderStatements() {
  const ul = $("#statements");
  ul.replaceChildren();
  for (const s of state.statements) {
    const li = document.createElement("li");
    const span = document.createElement("span");
    span.textContent = `${s.name}: ${s.rows} rows`;
    const rm = document.createElement("button");
    rm.type = "button";
    rm.textContent = "Remove";
    rm.addEventListener("click", () => busy(rm, async () => {
      state = await json("/api/statement/remove", { method: "POST", body: { name: s.name } });
      renderStatements();
    }));
    li.append(span, rm);
    ul.append(li);
  }
}

// ---------------------------------------------------------------------------- results

function escapeHtml(s) {
  return s.replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
}
function inline(s) {  // on escaped text: **bold**, *em*, `code`
  return s.replace(/`([^`]+)`/g, "<code>$1</code>").replace(/\*\*([^*]+)\*\*/g, "<strong>$1</strong>").replace(/(^|[^*])\*([^*\s][^*]*)\*/g, "$1<em>$2</em>");
}
function markdown(md) {  // headings, paragraphs, lists, tables: enough for the report
  const out = [];
  const lines = md.split("\n");
  for (let i = 0; i < lines.length; i++) {
    const l = lines[i];
    if (!l.trim()) continue;
    const h = /^(#{1,4})\s+(.*)$/.exec(l);
    if (h) { out.push(`<h${h[1].length}>${inline(escapeHtml(h[2]))}</h${h[1].length}>`); continue; }
    if (l.startsWith("|")) {
      const rows = [];
      while (i < lines.length && lines[i].startsWith("|")) rows.push(lines[i++]);
      i--;
      const cells = (r) => r.replace(/^\||\|$/g, "").split("|").map((c) => inline(escapeHtml(c.trim())));
      const body = rows.filter((r, k) => k !== 1 || !/^\|[\s:|-]+\|?$/.test(r));
      out.push("<table><thead><tr>" + cells(body[0]).map((c) => `<th>${c}</th>`).join("") + "</tr></thead><tbody>" +
               body.slice(1).map((r) => "<tr>" + cells(r).map((c) => `<td>${c}</td>`).join("") + "</tr>").join("") + "</tbody></table>");
      continue;
    }
    const li = /^\s*(?:[-*]|\d+\.)\s+(.*)$/.exec(l);
    if (li) {
      const ordered = /^\s*\d+\./.test(l), items = [];
      while (i < lines.length && /^\s*(?:[-*]|\d+\.)\s+/.test(lines[i])) items.push(/^\s*(?:[-*]|\d+\.)\s+(.*)$/.exec(lines[i++])[1]);
      i--;
      const tag = ordered ? "ol" : "ul";
      out.push(`<${tag}>` + items.map((x) => `<li>${inline(escapeHtml(x))}</li>`).join("") + `</${tag}>`);
      continue;
    }
    const para = [l];
    while (i + 1 < lines.length && lines[i + 1].trim() && !/^(#|\||\s*(?:[-*]|\d+\.)\s)/.test(lines[i + 1])) para.push(lines[++i]);
    out.push(`<p>${inline(escapeHtml(para.join(" ")))}</p>`);
  }
  return out.join("\n");
}

async function download(name) {
  const r = await api("/api/file?name=" + encodeURIComponent(name));
  const url = URL.createObjectURL(await r.blob());
  const a = Object.assign(document.createElement("a"), { href: url, download: name });
  document.body.append(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

function renderResults(rep) {
  $("#report").innerHTML = markdown(rep.markdown);  // escaped piece by piece in markdown()
  $("#saved-to").textContent = `Saved on this computer in ${rep.folder}`;
  const files = $("#files");
  files.replaceChildren();
  for (const f of rep.files) {
    const a = document.createElement("a");
    a.href = "#";
    a.textContent = f.label;
    a.addEventListener("click", (e) => { e.preventDefault(); download(f.name).catch(showError); });
    files.append(a);
  }
}

// ---------------------------------------------------------------------------- wiring

addEventListener("DOMContentLoaded", async () => {
  try {
    state = await json("/api/state");
  } catch (e) {
    showError(new Error("this page has to be opened from Optum (start Optum again)"));
    return;
  }
  renderConsent();
  renderUpdates();
  relay();
  for (const [id, yes] of [["#updates-yes", true], ["#updates-no", false]])
    $(id).addEventListener("click", (e) => busy(e.target, async () => {
      state = await json("/api/updates", { method: "POST", body: { check: yes } });
      renderUpdates();
    }));
  $("#update-get").addEventListener("click", (e) => busy(e.target, () => json("/api/open-download", { method: "POST", body: {} })));
  // Back to the window: your AI may have suggested something meanwhile.
  addEventListener("focus", async () => {
    if ($("#review") && !$("#review").hidden) {
      state = await json("/api/state").catch(() => state);
      renderTools();
    }
  });
  for (const [id, yes] of [["#consent-yes", true], ["#consent-no", false]])
    $(id).addEventListener("click", (e) => busy(e.target, async () => {
      state = await json("/api/telemetry", { method: "POST", body: { consent: yes } });
      renderConsent();
    }));
  $("#scan-form").addEventListener("submit", (e) => {
    e.preventDefault();
    const f = e.target, button = f.querySelector("button");
    busy(button, async () => {
      state = await json("/api/scan", { method: "POST", body: { browsers: f.browsers.checked, apps: f.apps.checked } });
      renderTools();
      show("review");
    });
  });
  $("#skip-scan").addEventListener("click", (e) => { e.preventDefault(); renderTools(); show("review"); });
  $("#include-used").addEventListener("click", (e) => busy(e.target, async () => {
    for (const t of state.tools.filter((x) => x.used && !x.decision))
      state = await json("/api/decide", { method: "POST", body: { vendor: t.vendor, decision: "include" } });
    renderTools();
  }));
  $("#add-form").addEventListener("submit", (e) => {
    e.preventDefault();
    const input = $("#add-name");
    busy(e.target.querySelector("button"), async () => {
      state = await json("/api/add", { method: "POST", body: { name: input.value } });
      input.value = "";
      renderTools();
    });
  });
  $("#to-costs").addEventListener("click", () => {
    if (!state.tools.some((t) => t.decision === "include")) return showError(new Error("include at least one tool first"));
    renderStatements();
    show("costs");
  });
  $("#statement").addEventListener("change", async (e) => {
    for (const file of e.target.files)
      try {
        state = await json("/api/statement?name=" + encodeURIComponent(file.name), { method: "POST", body: await file.text(), raw: true });
      } catch (err) { showError(err); }
    e.target.value = "";
    renderStatements();
  });
  $("#back-review").addEventListener("click", () => { renderTools(); show("review"); });
  $("#make-report").addEventListener("click", (e) => busy(e.target, async () => {
    state.report = await json("/api/report", { method: "POST", body: {} });  // the Dashboard reads its figures
    renderResults(state.report);
    show("results");
  }));
  $("#back-costs").addEventListener("click", () => { renderStatements(); show("costs"); });
  $("#forget").addEventListener("click", (e) => forgetAll(e.target));
  $("#forget-settings").addEventListener("click", (e) => forgetAll(e.target));
  $("#dash-go").addEventListener("click", () => go("audit"));
  addEventListener("hashchange", () => go(location.hash.replace(/^#\//, "")));
  if (state.report) { renderResults(state.report); show("results"); }
  else if (state.scanned) { renderTools(); show("review"); }
  else show("start");
  go(location.hash.replace(/^#\//, ""));
});
