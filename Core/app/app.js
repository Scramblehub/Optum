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
const VIEWS = ["dashboard", "assistant", "audit", "findings", "plans", "safety", "scene", "flows", "proposal", "develop", "data", "settings"];
function go(view) {
  if (!VIEWS.includes(view)) view = state && state.scanned ? "dashboard" : "audit";
  document.querySelectorAll(".view").forEach((v) => { v.hidden = v.dataset.view !== view; });
  document.querySelectorAll("[data-go]").forEach((a) => {
    if (a.dataset.go === view) a.setAttribute("aria-current", "page");
    else a.removeAttribute("aria-current");
  });
  if (location.hash !== "#/" + view) history.replaceState(null, "", "#/" + view);
  if (view === "dashboard") renderDashboard();
  if (view === "assistant") renderAssistant();
  if (view === "findings") renderFindings();
  if (view === "plans") renderPlans();
  if (view === "settings") renderSettings();
  if (view === "audit") renderTools();
  window.scrollTo(0, 0);
}

// Amounts in their currency (a statement's, else the person's own); a plain number when neither is known.
function money(x, cur) { return moneyIn(x, cur, 0); }
function moneyIn(x, cur, digits) {
  const c = cur || (state && state.currency);
  try { if (c) return new Intl.NumberFormat(undefined, { style: "currency", currency: c, maximumFractionDigits: digits }).format(x); }
  catch (e) { /* not a currency Intl knows */ }
  return x.toLocaleString(undefined, { maximumFractionDigits: digits }) + (c ? " " + c : "");
}

// ---------------------------------------------------------------------------- the dashboard

// What Optum knows so far. The joins and sums are made in C++ (/api/dashboard); this only draws them.
const ACTION_WORDS = { cancel: "Cancel it", consolidate: "Merge it into another", build: "Build your own", keep: "Keep it", decide: "Your call" };
const SVGNS = "http://www.w3.org/2000/svg";
let dash = null;

function el(tag, cls, text) {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (text !== undefined) e.textContent = text;
  return e;
}
// A button (never a form's submit) that runs onClick.
function button(cls, label, onClick) {
  const b = el("button", cls, label);
  b.type = "button";
  if (onClick) b.addEventListener("click", onClick);
  return b;
}
// A link that runs onClick instead of going anywhere.
function actionLink(text, onClick) {
  const a = el("a", "", text);
  a.href = "#";
  a.addEventListener("click", (e) => { e.preventDefault(); onClick(); });
  return a;
}
function svg(tag, attrs) {
  const e = document.createElementNS(SVGNS, tag);
  for (const k in attrs) e.setAttribute(k, attrs[k]);
  return e;
}
function hoursText(h) {
  if (!h) return "none";
  if (h < 1) return `${Math.max(1, Math.round(h * 60))} min`;
  return `${h < 10 ? h.toFixed(1) : Math.round(h).toLocaleString()} h`;
}
function day(iso, withYear) {
  if (!iso) return "–";
  const o = { day: "numeric", month: "short", timeZone: "UTC" };
  if (withYear) o.year = "numeric";
  return new Date(iso.slice(0, 10) + "T00:00:00Z").toLocaleDateString(undefined, o);
}
function moneyCents(x, cur) { return moneyIn(x, cur, x < 10 ? 2 : 0); }
// A round step for an axis reaching max: 1, 2 or 5 times a power of ten, about four ticks.
function niceStep(max) {
  const raw = Math.max(max, 0.5) / 4, p = Math.pow(10, Math.floor(Math.log10(raw)));
  return [1, 2, 5, 10].map((m) => m * p).find((s) => s >= raw);
}
// A bar: square on the baseline, 4px rounded at its end.
function barPath(x, y, w, h) {
  const r = Math.min(4, w / 2, h);
  return `M${x},${y + h}V${y + r}Q${x},${y} ${x + r},${y}H${x + w - r}Q${x + w},${y} ${x + w},${y + r}V${y + h}Z`;
}

async function renderDashboard() {
  $("#dash-start").hidden = !!state.scanned;  // the sidebar's Audit does it once there's something to show
  const body = $("#dash-body");
  if (!state.scanned) {
    $("#dash-lead").textContent = "Nothing here yet: start your audit, and what Optum finds will show up here.";
    $("#dash-tiles").replaceChildren();
    body.hidden = true;
    return;
  }
  try { dash = await json("/api/dashboard"); } catch (e) { showError(e); return; }
  const d = dash, m = d.money, cur = m && m.currency;
  $("#dash-lead").textContent = m ? "Your use, what it costs, and what to do about it." : "Your use so far. Add a statement to your audit for costs and savings.";

  // The figures. Savings lead when there's a report; time on your tools when there isn't.
  const tiles = [];
  if (m) {
    const all = (m.saving_monthly || 0) + (m.build_saving_monthly || 0);
    tiles.push(["You could save", money(all, cur) + " a month",
      `${money(m.saving_monthly || 0, cur)} by cancelling or merging, ${money(m.build_saving_monthly || 0, cur)} more by building your own`, true]);
    tiles.push(["You pay a month", money(m.monthly_spend, cur), `for the ${d.counts.included === 1 ? "tool" : d.counts.included + " tools"} in your audit`]);
  }
  if (m && typeof m.saved_monthly === "number") {
    tiles.push(["Saved so far", money(m.saved_monthly, cur) + " a month", m.saved_monthly ? "from the steps you've done in Plans" : "tick off the steps in Plans as you go"]);
  }
  if (d.time && d.time.switches > 0) {
    tiles.push(["Switching", `${d.time.switches_per_day} a day`, "between your work tools, on the days you use them" +
      (d.time.back_minutes_week ? `; ${perWeek(d.time.back_minutes_week)} going back and forth` : "")]);
  }
  tiles.push(["Time on your tools", hoursText(d.hours), `on ${d.active_days} days in the last ${d.weeks.length} weeks`, !m]);
  tiles.push(["In your audit", d.counts.included === 1 ? "1 tool" : `${d.counts.included} tools`, `${d.counts.found} found · ${d.counts.skipped} skipped · ${d.counts.personal} personal`]);
  const box = $("#dash-tiles");
  box.replaceChildren();
  for (const [label, value, sub, hero] of tiles) {
    const t = el("div", hero ? "tile hero" : "tile");
    t.append(el("span", "", label), el("strong", "", value), el("small", "", sub));
    box.append(t);
  }
  body.hidden = false;
  renderAttention(d);
  renderWeekChart(d);
  renderToolTable(d);
}

function renderAttention(d) {
  const ul = $("#dash-attention"), cur = d.money && d.money.currency;
  ul.replaceChildren();
  const action = (label, step) => button("", label, () => { go("audit"); if (step === "review") renderTools(); show(step); });
  for (const a of d.attention) {
    const li = el("li");
    let text = "", btn = null;
    if (a.kind === "cancel_before") {
      text = `Cancel ${a.vendor} before ${day(a.date)}: it renews then, at ${money(a.monthly, cur)} a month, and you don't use it.`;
      btn = action("Your report", "results");
    } else if (a.kind === "cancel") {
      text = `${a.vendor} isn't used: cancelling it saves ${money(a.monthly, cur)} a month.` + (a.date ? ` It renews ${day(a.date)}.` : "");
      btn = action("Your report", "results");
    } else if (a.kind === "paid_unused") {
      text = `${a.vendor} costs ${money(a.monthly, cur)} a month, and you used it for under an hour in ${d.weeks.length} weeks.`;
    } else if (a.kind === "undecided") {
      text = a.count === 1 ? "1 tool is waiting for you to include it or not." : `${a.count} tools are waiting for you to include them or not.`;
      btn = action("Decide", "review");
    } else if (a.kind === "no_prices") {
      text = "Add a bank or card statement to see what each tool costs, and what you'd save.";
      btn = action("Add a statement", "costs");
    } else continue;
    li.append(el("span", "", text));
    if (btn) li.append(btn);
    ul.append(li);
  }
  $("#dash-attention-panel").hidden = !ul.children.length;
}

function renderWeekChart(d) {
  const box = $("#dash-chart"), tip = $("#dash-tip");
  box.replaceChildren();
  const n = d.weeks.length, W = Math.max(280, box.clientWidth || 560), H = 170;
  const pad = { l: 44, r: 8, t: 10, b: 28 }, pw = W - pad.l - pad.r, ph = H - pad.t - pad.b;
  const max = Math.max(...d.weekly_hours, 0), step = niceStep(max), top = Math.max(step, Math.ceil(max / step) * step);
  const y = (v) => pad.t + ph - (v / top) * ph, band = pw / n, bw = Math.min(24, band - 2);
  const s = svg("svg", { width: W, height: H, viewBox: `0 0 ${W} ${H}`, role: "img",
    "aria-label": `Hours a week on your tools, ${n} weeks: ${hoursText(d.hours)} in all. The table below has each week.` });
  for (let v = 0; v <= top + 1e-9; v += step) {
    s.append(svg("line", { x1: pad.l, x2: W - pad.r, y1: y(v), y2: y(v), class: v === 0 ? "axis" : "grid" }));
    const t = svg("text", { x: pad.l - 8, y: y(v) + 4, "text-anchor": "end", class: "tick" });
    t.textContent = Number.isInteger(v) ? `${v} h` : `${v.toFixed(1)} h`;
    s.append(t);
  }
  const every = Math.ceil(n / Math.max(1, Math.floor(pw / 70)));  // as many dates as fit
  const first = d.tools.filter((t) => t.hours > 0);
  d.weekly_hours.forEach((h, i) => {
    const x = pad.l + i * band + (band - bw) / 2;
    const bar = svg("path", { d: barPath(x, y(h), bw, Math.max(0, y(0) - y(h))), class: "bar" });
    s.append(bar);
    if (i % every === 0) {
      const t = svg("text", { x: x + bw / 2, y: H - 8, "text-anchor": "middle", class: "tick" });
      t.textContent = day(d.weeks[i]);
      s.append(t);
    }
    // The whole column is the target, bigger than the bar; the same readout on keyboard focus.
    const hit = svg("rect", { x: pad.l + i * band, y: pad.t, width: band, height: ph, class: "hit", tabindex: 0 });
    const showTip = () => {
      bar.classList.add("on");
      tip.replaceChildren(el("strong", "", hoursText(h)), el("span", "", ` in the week of ${day(d.weeks[i], true)}`));
      const most = first.map((t) => [t.vendor, t.weekly_hours[i]]).filter((p) => p[1] > 0).sort((a, b) => b[1] - a[1]).slice(0, 3);
      for (const [v, hh] of most) tip.append(el("div", "tip-row", `${v}: ${hoursText(hh)}`));
      tip.hidden = false;
      const r = hit.getBoundingClientRect(), host = box.getBoundingClientRect();
      tip.style.left = `${Math.min(window.innerWidth - tip.offsetWidth - 8, r.left + r.width / 2 - tip.offsetWidth / 2) + window.scrollX}px`;
      tip.style.top = `${host.top + window.scrollY + y(h) - tip.offsetHeight - 10}px`;
    };
    const hideTip = () => { bar.classList.remove("on"); tip.hidden = true; };
    hit.addEventListener("pointerenter", showTip);
    hit.addEventListener("focus", showTip);
    hit.addEventListener("pointerleave", hideTip);
    hit.addEventListener("blur", hideTip);
    s.append(hit);
  });
  box.append(s);
  $("#dash-chart-note").textContent =
    `From your browser history, ${day(d.weeks[0])} to ${day(d.as_of, true)}.`;
  const tb = $("#dash-weeks tbody");
  tb.replaceChildren();
  d.weekly_hours.forEach((h, i) => {
    const tr = el("tr");
    tr.append(el("td", "", day(d.weeks[i], true)), el("td", "num", hoursText(h)));
    tb.append(tr);
  });
}

// Each tool's weeks on one scale, so a small bar means little use, not a small chart.
function sparkline(t, top) {
  const n = t.weekly_hours.length, W = 104, H = 26, band = W / n, bw = Math.max(2, band - 2);
  const s = svg("svg", { width: W, height: H, viewBox: `0 0 ${W} ${H}`, class: "spark", role: "img",
    "aria-label": `${t.vendor}: ${hoursText(t.hours)} in ${n} weeks` });
  s.append(svg("line", { x1: 0, x2: W, y1: H - 0.5, y2: H - 0.5, class: "axis" }));
  t.weekly_hours.forEach((h, i) => {
    if (h <= 0) return;
    const bh = Math.max(1.5, (h / top) * (H - 2));
    s.append(svg("path", { d: barPath(i * band + (band - bw) / 2, H - bh, bw, bh), class: "bar" }));
  });
  return s;
}

function renderToolTable(d) {
  const tb = $("#dash-tools tbody"), cur = d.money && d.money.currency;
  tb.replaceChildren();
  $("#dash-tools").classList.toggle("no-prices", !d.money);
  const top = Math.max(0.5, ...d.tools.flatMap((t) => t.weekly_hours));
  for (const t of d.tools) {
    const tr = el("tr");
    const name = el("td", "tool-name");
    name.append(el("strong", "", t.vendor));
    if (t.added) name.append(el("small", "", "added by you"));
    else if (!t.decision) name.append(el("small", "", "not decided yet"));
    const spark = el("td");
    if (t.added) spark.append(el("span", "small", "not in your history"));
    else spark.append(sparkline(t, top));
    const per = t.per_hour != null ? moneyCents(t.per_hour, cur) : t.monthly && !t.added ? "barely used" : "";
    tr.append(name, spark, el("td", "num", t.added ? "" : hoursText(t.hours)), el("td", "", t.last_used ? day(t.last_used) : ""),
      el("td", "num price", t.monthly != null ? money(t.monthly, cur) : ""), el("td", "num price", per),
      el("td", "price" + (t.action ? " verdict " + t.action : ""), t.action ? ACTION_WORDS[t.action] || t.action : ""));
    tb.append(tr);
  }
  $("#dash-tools-note").textContent = d.money ? `· costs from your report of ${day(d.report_stamp, true)}` : "";
}

window.addEventListener("resize", () => {
  clearTimeout(window.__dashResize);
  window.__dashResize = setTimeout(() => { if (dash && !$("#dash-body").hidden && !document.querySelector('[data-view="dashboard"]').hidden) renderWeekChart(dash); }, 150);
});

// ---------------------------------------------------------------------------- findings and plans

// From the last audit: what could go and why, and the steps to it. Grouped, ordered and summed in C++
// (/api/plans); this draws them, and ticks steps off.
const GROUPS = {
  unused: ["Not used", "Paid for, and not used in the weeks Optum looked at."],
  same_job: ["Doing the same job", "Another of your tools does this too, and you use that one more."],
  build: ["Could be your own", "Mostly keeping records and running simple steps: software your AI builds could do it."],
  keep: ["Keep", "Worth keeping: they handle money or regulated work, are shared with other people, or do what only they can."],
  decide: ["Your call", "Optum doesn't know these well enough to say: decide what they're for."],
};
let plansData = null;

async function loadPlans() {
  try { plansData = await json("/api/plans"); } catch (e) { showError(e); return null; }
  return plansData;
}

function evidence(it) {
  const parts = [];
  if (typeof it.hours === "number") parts.push(it.hours ? `${hoursText(it.hours)} on ${it.active_days} day${it.active_days === 1 ? "" : "s"}` : "not used");
  if (it.last_used) parts.push("last used " + day(it.last_used, true));
  if (it.renews) parts.push("renews " + day(it.renews, true));
  return parts.join(" · ");
}

async function renderFindings() {
  const p = await loadPlans();
  if (!p) return;
  const box = $("#fi-groups"), cur = p.currency;
  box.replaceChildren();
  $("#fi-next").hidden = !p.plans.length;
  if (!p.findings.length) {
    $("#fi-lead").textContent = "Nothing yet: make your audit, and what could go shows up here, with why.";
    return;
  }
  $("#fi-lead").textContent = `From your audit of ${day(p.report_stamp, true)}: what could go, and why. The evidence is what Optum saw on this computer.`;
  renderTime(p.time);
  for (const g of p.findings) {
    const [title, sub] = GROUPS[g.group] || [g.group, ""];
    const panel = el("section", "panel finding " + g.group);
    const h = el("h2", "", title);
    if (typeof g.monthly === "number" && g.group !== "keep") h.append(el("span", "small", ` ${money(g.monthly, cur)} a month`));
    panel.append(h, el("p", "small", sub));
    const ul = el("ul", "finding-list");
    for (const it of g.items) {
      const li = el("li");
      const head = el("div", "finding-head");
      head.append(el("strong", "", it.vendor), el("span", "num", typeof it.monthly === "number" ? money(it.monthly, cur) + " a month" : ""));
      li.append(head);
      const ev = evidence(it);
      if (ev) li.append(el("div", "small", ev));
      const why = [it.why, it.also].filter(Boolean).join(". ");
      if (why) li.append(el("p", "", why.charAt(0).toUpperCase() + why.slice(1) + "."));
      ul.append(li);
    }
    panel.append(ul);
    box.append(panel);
  }
}

// Minutes a week, as words: "about 25 min a week", "about 1.5 h a week".
function perWeek(min) {
  if (min < 1) return "under a minute a week";
  return min >= 60 ? `about ${(min / 60).toFixed(1)} h a week` : `about ${Math.round(min)} min a week`;
}

// Time beside the money: hours in the tools, switching between them, and the back-and-forth.
function renderTime(t) {
  const panel = $("#fi-time");
  panel.hidden = !t || !(t.hours_week > 0);
  if (panel.hidden) return;
  const tiles = $("#fi-time-tiles"), list = $("#fi-time-list");
  tiles.replaceChildren();
  list.replaceChildren();
  for (const [label, value, sub] of [
    ["On your work tools", hoursText(t.hours_week) + " a week", `over the last ${t.weeks} weeks`],
    ["Switching", `${t.switches_per_day} times a day`, `${t.switches} switches between your work tools, on the days you used them`],
    ["Back-and-forth", t.back_minutes_week ? perWeek(t.back_minutes_week) : "none", "going to another tool and straight back"]]) {
    const tile = el("div", "tile");
    tile.append(el("span", "", label), el("strong", "", value), el("small", "", sub));
    tiles.append(tile);
  }
  for (const p of t.pairs) {
    const li = el("li");
    const head = el("div", "finding-head");
    head.append(el("strong", "", `${p.a} and ${p.b}`), el("span", "num", `${p.switches} switches`));
    li.append(head, el("div", "small", `on ${p.days} day${p.days === 1 ? "" : "s"}` +
      (p.back_and_forth ? ` · back and forth ${p.back_and_forth} time${p.back_and_forth === 1 ? "" : "s"}, ${perWeek(p.minutes_week)}` : "")));
    list.append(li);
  }
  const words = { unused: "in tools you don't need", same_job: "in tools doing the same job as another", build: "in tools your own software could replace (the work stays, in one place)" };
  for (const g of t.could_go) {
    if (!(g.hours_week > 0)) continue;
    const li = el("li");
    li.append(el("p", "", `${hoursText(g.hours_week)} a week ${words[g.group] || ""}: ${g.tools.join(", ")}.`));
    list.append(li);
  }
}

// A step in words: what to do, to which tool, by when.
function stepText(s) {
  if (s.step === "cancel") return `Cancel ${s.tool}` + (s.by ? ` before it renews on ${day(s.by, true)}` : "");
  if (s.step === "move") return `Move what you keep in ${s.tool} into ${s.into || "the tool you keep"}`;
  if (s.step === "seats") return `Drop the seats nobody uses in ${s.tool}`;
  if (s.step === "brief") return "Give your AI the brief from your report";
  if (s.step === "trial") return "Use what it builds alongside your tools for two weeks, until you trust it";
  return s.step;
}
function planTitle(p) {
  if (p.kind === "cancel") return `Cancel ${p.tools[0]}`;
  if (p.kind === "consolidate") return `Merge ${p.tools[0]} into ${(p.steps[0] && p.steps[0].into) || "another tool"}`;
  if (p.kind === "seats") return `Fewer seats in ${p.tools[0]}`;
  if (p.kind === "build") return `Build your own, instead of ${p.tools.join(", ")}`;
  return p.kind;
}

async function renderPlans() {
  const d = await loadPlans();
  if (!d) return;
  drawPlans(d);
}
function drawPlans(d) {
  const list = $("#pl-list"), cur = d.currency, tiles = $("#pl-tiles");
  list.replaceChildren();
  tiles.replaceChildren();
  $("#pl-note").hidden = !d.plans.length;
  if (!d.plans.length) {
    $("#pl-lead").textContent = d.findings.length ? "Nothing to do: Optum found nothing to cancel, merge or build." :
      "Nothing to plan yet: make your audit, and its findings turn into steps here.";
    return;
  }
  const steps = d.plans.flatMap((p) => p.steps), done = steps.filter((s) => s.done).length;
  $("#pl-lead").textContent = "The steps from your findings, cancelling first. Tick each one off once you've done it.";
  for (const [label, value, sub, hero] of [
    ["Saved so far", money(d.saved_monthly, cur) + " a month", `of ${money(d.possible_monthly, cur)} a month in your plan`, true],
    ["Steps done", `${done} of ${steps.length}`, `${d.plans.filter((p) => p.done).length} of ${d.plans.length} plans finished`]]) {
    const t = el("div", hero ? "tile hero" : "tile");
    t.append(el("span", "", label), el("strong", "", value), el("small", "", sub));
    tiles.append(t);
  }
  for (const p of d.plans) {
    const li = el("li", "panel plan" + (p.done ? " done" : ""));
    const head = el("div", "plan-head");
    const gains = [typeof p.monthly === "number" ? `saves ${money(p.monthly, cur)} a month` : "",
      p.time_back_week > 0 ? `${perWeek(p.time_back_week)} of back-and-forth` : ""].filter(Boolean).join(" and ");
    head.append(el("h2", "", planTitle(p)), el("span", "small", gains));
    li.append(head);
    const ul = el("ul", "plan-steps");
    for (const s of p.steps) {
      const row = el("li");
      const label = el("label");
      const box = el("input");
      box.type = "checkbox";
      box.checked = !!s.done;
      box.addEventListener("change", async () => {
        box.disabled = true;
        try { drawPlans(plansData = await json("/api/plans/step", { method: "POST", body: { id: s.id, done: box.checked } })); }
        catch (e) { showError(e); box.checked = !box.checked; box.disabled = false; }
      });
      label.append(box, el("span", "", stepText(s)));
      row.append(label);
      if (s.step === "brief") row.append(actionLink("Get the brief", () => download("brief-for-your-ai.md").catch(showError)));
      const meta = [s.done ? "done " + day(s.done) : "", typeof s.saves === "number" ? `saves ${money(s.saves, cur)} a month` : ""].filter(Boolean).join(" · ");
      if (meta) row.append(el("span", "small", meta));
      ul.append(row);
    }
    li.append(ul);
    list.append(li);
  }
}

// ---------------------------------------------------------------------------- the assistant

// A conversation with the person's own AI. The app's server runs it and turns each provider's output into
// the same events; this draws them, as they come and again from a saved conversation.
const as = { info: null, conversation: null, run: null, after: 0, bubble: null, text: "", chips: {}, starters: true };
const STARTERS = ["Which of my tools look personal rather than work?", "Suggest decisions for the tools I haven't decided yet",
  "Which tools do I barely use?"];

// A little Markdown, built as elements (never as HTML): paragraphs, - and 1. lists, **bold** and `code`.
function chatInline(parent, text) {
  const re = /(\*\*[^*]+\*\*|`[^`]+`)/g;
  let at = 0, m;
  while ((m = re.exec(text))) {
    if (m.index > at) parent.append(document.createTextNode(text.slice(at, m.index)));
    parent.append(m[0][0] === "*" ? el("strong", "", m[0].slice(2, -2)) : el("code", "", m[0].slice(1, -1)));
    at = m.index + m[0].length;
  }
  if (at < text.length) parent.append(document.createTextNode(text.slice(at)));
}
function chatMarkdown(box, text) {
  box.replaceChildren();
  let list = null;
  for (const raw of text.split("\n")) {
    const line = raw.trimEnd(), li = line.match(/^\s*(?:[-*]|\d+\.)\s+(.*)$/);
    if (li) {
      const kind = /^\s*\d+\./.test(line) ? "ol" : "ul";
      if (!list || list.tagName.toLowerCase() !== kind) { list = el(kind); box.append(list); }
      const item = el("li");
      chatInline(item, li[1]);
      list.append(item);
    } else if (!line.trim()) list = null;
    else {
      list = null;
      const p = el("p");
      chatInline(p, line.replace(/^#+\s*/, ""));
      box.append(p);
    }
  }
}

function toolLabel(name, input) {
  if (name === "list_tools") return "Looked at your tools";
  if (name === "propose_decision") {
    const words = { include: "include", exclude: "skip", personal: "personal" };
    return `Suggested ${words[input && input.decision] || (input && input.decision) || "a decision"} for ${(input && input.vendor) || "a tool"}`;
  }
  return `Used ${name}`;
}

async function renderAssistant() {
  try { as.info = await json("/api/assistant"); } catch (e) { showError(e); return; }
  const sel = $("#as-provider");
  sel.replaceChildren();
  for (const p of as.info.providers) {
    const o = el("option", "", p.name + (p.ready ? "" : " (to set up)"));
    o.value = p.id;
    sel.append(o);
  }
  sel.value = as.info.provider;
  renderSetup();
  renderConversations();
  if (!$("#as-log").children.length) renderStarters();
}

// The saved conversations, newest first: open one to read it again and carry on, or delete it.
function renderConversations() {
  const list = (as.info && as.info.conversations) || [], ul = $("#as-list");
  $("#as-history").hidden = !list.length;
  ul.replaceChildren();
  for (const c of list) {
    const name = (as.info.providers.find((p) => p.id === c.provider) || {}).name || c.provider;
    const li = el("li", c.id === as.conversation ? "current" : "");
    const open = button("link", c.title || "(untitled)", () => openConversation(c.id).catch(showError));
    if (c.id === as.conversation) open.setAttribute("aria-current", "true");
    const del = button("", "Delete", () => busy(del, async () => {
      as.info = await json("/api/assistant/conversation/delete", { method: "POST", body: { id: c.id } });
      if (c.id === as.conversation) { as.conversation = null; renderStarters(); }
      renderConversations();
    }));
    li.append(open, el("span", "small", `${day(c.updated, true)} · ${name} · ${c.turns} message${c.turns === 1 ? "" : "s"}`), del);
    ul.append(li);
  }
}

async function openConversation(id) {
  if (as.run) return;
  const c = await json("/api/assistant/conversation?id=" + encodeURIComponent(id));
  if (c.provider && c.provider !== $("#as-provider").value) {  // a conversation keeps its AI
    as.info = await json("/api/assistant/settings", { method: "POST", body: { provider: c.provider } });
    $("#as-provider").value = c.provider;
    renderSetup();
  }
  $("#as-log").replaceChildren();
  as.starters = false;
  for (const t of c.turns) {
    bubble("me").append(el("p", "", t.you));
    startReply();
    drawEvents(t.events);
    endReply();
  }
  as.conversation = id;
  renderConversations();
  scrollDown();
}

function current() { return as.info && as.info.providers.find((p) => p.id === $("#as-provider").value); }

function renderSetup() {
  const p = current();
  if (!p) return;
  const open = !p.ready || p.id === "openai" && $("#as-setup").dataset.editing === "1";
  $("#as-setup").hidden = p.ready && p.id !== "openai";
  const where = p.ready && p.id === "openai" ? ` Using ${p.model} at ${p.base_url}${p.key ? ", with your key" : ""}.` : "";
  $("#as-detail").textContent = p.detail + where;
  const form = $("#as-model-form");
  form.hidden = p.id !== "openai" || (p.ready && !open);
  if (p.id === "openai") {
    const sel = $("#as-service");
    if (!sel.options.length) {
      for (const sv of p.services) {
        const o = el("option", "", sv.name);
        o.value = sv.id;
        sel.append(o);
      }
    }
    if (!form.dataset.filled) {  // the saved choice, once; after that the person's typing wins
      $("#as-url").value = p.base_url || p.services[0].base_url;
      $("#as-model").value = p.model || "";
      form.dataset.filled = "1";
      sel.value = serviceFor($("#as-url").value).id;
    }
    renderService();
    let change = $("#as-change");
    if (p.ready && form.hidden) {
      if (!change) {
        change = button("", "Change", () => { $("#as-setup").dataset.editing = "1"; renderSetup(); });
        change.id = "as-change";
        $("#as-detail").after(change);
      }
      change.hidden = false;
    } else if (change) change.hidden = true;
  }
  $("#as-send").disabled = !p.ready || !!as.run;
}

// The preset an address belongs to (by its start), else "Another address".
function serviceFor(url) {
  const p = current(), list = (p && p.services) || [];
  const u = (url || "").trim().replace(/\/+$/, "");
  return list.find((sv) => sv.base_url && sv.id !== "local" && u.startsWith(sv.base_url)) ||
    (/^http:\/\//.test(u) || !u ? list.find((sv) => sv.id === "local") : list.find((sv) => sv.id === "other")) || {};
}

// The key field: shown for services that take a key and for any https:// address; says when one is saved.
function renderService() {
  const p = current(), sv = (p.services || []).find((x) => x.id === $("#as-service").value) || {};
  const url = $("#as-url").value.trim(), https = url.startsWith("https://");
  const saved = p.key && url.replace(/\/+$/, "") === (p.base_url || "").replace(/\/+$/, "");
  $("#as-key-row").hidden = !(sv.key || https);
  $("#as-key").placeholder = saved ? "saved (type a new one to replace it)" : sv.key ? "needed" : "if it needs one";
  $("#as-key-note").hidden = !saved && !$("#as-key").value;
  $("#as-forget-key").hidden = !saved;
  $("#as-hint").textContent = sv.hint || "";
}

function renderStarters() {
  const log = $("#as-log");
  log.replaceChildren();
  const box = el("div", "chat-empty");
  box.append(el("p", "", "Ask your AI about the tools Optum found. It can look at them and suggest what to include; you decide."));
  for (const q of STARTERS) box.append(button("starter", q, () => { $("#as-input").value = q; send(); }));
  log.append(box);
  as.starters = true;
}

function bubble(who) {
  const log = $("#as-log");
  if (as.starters) { log.replaceChildren(); as.starters = false; }
  const b = el("div", "msg " + who);
  log.append(b);
  return b;
}
function scrollDown() { const log = $("#as-log"); log.scrollTop = log.scrollHeight; }

async function send() {
  const p = current(), input = $("#as-input"), message = input.value.trim();
  if (!p || !p.ready || !message || as.run) return;
  input.value = "";
  bubble("me").append(el("p", "", message));
  const status = startReply();
  scrollDown();
  let r;
  try {
    r = await json("/api/assistant/send", { method: "POST", body: { provider: p.id, conversation: as.conversation || "", message } });
  } catch (e) { status.textContent = "Couldn't start: " + (e.message || e); return; }
  as.run = r.run;
  as.after = 0;
  $("#as-stop").hidden = false;
  renderSetup();
  poll();
}

async function poll() {
  const run = as.run;
  if (!run) return;
  let r;
  try { r = await json(`/api/assistant/run?id=${encodeURIComponent(run)}&after=${as.after}`); }
  catch (e) { finishRun("Lost the conversation: " + (e.message || e)); return; }
  drawEvents(r.events);
  as.after = r.next;
  scrollDown();
  if (r.done) { finishRun(); return; }
  setTimeout(poll, 250);
}

// The AI's reply bubble, empty: its status line and its text. Returns the status line.
function startReply() {
  as.bubble = bubble("ai");
  as.text = "";
  as.chips = {};
  const status = el("p", "msg-status", "Thinking…");
  as.bubble.append(status, el("div", "msg-text"));
  return status;
}

// Events into the reply bubble: the same for a reply as it comes and for one saved.
function drawEvents(events) {
  const b = as.bubble, body = b.querySelector(".msg-text"), status = b.querySelector(".msg-status");
  for (const e of events) {
    if (e.k === "start") as.conversation = e.conversation;
    else if (e.k === "thinking") { if (!as.text) status.textContent = "Thinking…"; }
    else if (e.k === "text") { as.text += e.t; status.hidden = true; chatMarkdown(body, as.text); }
    else if (e.k === "tool") {
      const chip = el("details", "chip pending");
      const sum = el("summary", "", toolLabel(e.name, e.input));
      chip.append(sum);
      as.chips[e.id] = { chip, name: e.name };
      b.insertBefore(chip, body);
      status.textContent = "Working…";
    } else if (e.k === "tool_result") {
      const c = as.chips[e.id];
      if (c) {
        c.chip.classList.remove("pending");
        if (e.error) c.chip.classList.add("failed");
        c.chip.append(el("pre", "", e.t));
        if (c.name === "propose_decision" && !e.error) {
          c.chip.after(button("link", "Review it in the Audit", () => { go("audit"); renderTools(); show("review"); }));
        }
      }
    } else if (e.k === "error") { const p = el("p", "msg-error", e.t); b.append(p); }
    else if (e.k === "stopped") b.append(el("p", "msg-status", "Stopped."));
  }
}

// The reply bubble's status, once it has ended: hidden when there's an answer, else why not.
function endReply(problem) {
  if (as.bubble) {
    const status = as.bubble.querySelector(".msg-status");
    if (status && as.text) status.hidden = true;
    else if (status && !problem && !as.bubble.querySelector(".msg-error, .chip")) status.textContent = "No answer.";
    else if (status && !as.text) status.hidden = true;
    if (problem) as.bubble.append(el("p", "msg-error", problem));
  }
}

function finishRun(problem) {
  endReply(problem);
  as.run = null;
  $("#as-stop").hidden = true;
  renderSetup();
  // Saved now: the list shows it (or its new time).
  json("/api/assistant").then((info) => { as.info = info; renderConversations(); }, () => {});
}

function wireAssistant() {
  $("#as-form").addEventListener("submit", (e) => { e.preventDefault(); send(); });
  $("#as-input").addEventListener("keydown", (e) => {
    if (e.key === "Enter" && !e.shiftKey && !e.isComposing) { e.preventDefault(); send(); }
  });
  $("#as-stop").addEventListener("click", () => { if (as.run) json("/api/assistant/stop", { method: "POST", body: { run: as.run } }).catch(() => {}); });
  $("#as-new").addEventListener("click", () => { if (as.run) return; as.conversation = null; renderStarters(); renderConversations(); $("#as-input").focus(); });
  $("#as-provider").addEventListener("change", async () => {
    try { as.info = await json("/api/assistant/settings", { method: "POST", body: { provider: $("#as-provider").value } }); } catch (e) { showError(e); }
    as.conversation = null;  // a conversation keeps its AI
    renderStarters();
    renderConversations();
    renderSetup();
  });
  $("#as-service").addEventListener("change", () => {
    const sv = current().services.find((x) => x.id === $("#as-service").value);
    if (sv) $("#as-url").value = sv.base_url;
    $("#as-model").value = "";
    $("#as-models").replaceChildren();
    renderService();
  });
  $("#as-url").addEventListener("input", () => { $("#as-service").value = serviceFor($("#as-url").value).id || "other"; renderService(); });
  $("#as-key").addEventListener("input", renderService);
  $("#as-find").addEventListener("click", (e) => busy(e.target, async () => {
    const r = await json("/api/assistant/models", { method: "POST", body: { base_url: $("#as-url").value.trim(), key: $("#as-key").value.trim() } });
    const dl = $("#as-models");
    dl.replaceChildren(...r.models.map((m) => Object.assign(el("option"), { value: m })));
    if (!$("#as-model").value && r.models.length) $("#as-model").value = r.models[0];
  }));
  $("#as-model-form").addEventListener("submit", (e) => {
    e.preventDefault();
    busy(e.submitter || $("#as-model-form button[type=submit]"), async () => {
      const openai = { base_url: $("#as-url").value.trim(), model: $("#as-model").value.trim() };
      if ($("#as-key").value.trim()) openai.key = $("#as-key").value.trim();
      as.info = await json("/api/assistant/settings", { method: "POST", body: { provider: "openai", openai } });
      $("#as-key").value = "";
      $("#as-setup").dataset.editing = "";
      as.conversation = null;
      renderSetup();
    });
  });
  $("#as-forget-key").addEventListener("click", (e) => busy(e.target, async () => {
    const p = current();
    as.info = await json("/api/assistant/settings", { method: "POST", body: { openai: { base_url: p.base_url, model: p.model, key: "" } } });
    renderSetup();
  }));
}

// ---------------------------------------------------------------------------- AI connections

// Optum's three MCP servers, apart and managed here. Only what Solo runs can be switched; the Workshop's
// two are shown for what they are, with the command an engagement uses.
let ai = null;

function copyButton(text) {
  const b = button("copy", "Copy", async () => {
    try { await navigator.clipboard.writeText(text); b.textContent = "Copied"; }
    catch (e) { b.textContent = "Select and copy it"; }
    setTimeout(() => { b.textContent = "Copy"; }, 1800);
  });
  return b;
}
function codeBlock(text) {
  const w = el("div", "code-row"), pre = el("pre"), code = el("code", "", text);
  pre.append(code);
  w.append(pre, copyButton(text));
  return w;
}

async function setAI(body) {
  try { ai = await json("/api/ai", { method: "POST", body }); renderAI(); } catch (e) { showError(e); }
}

async function renderAIConnections() {
  try { ai = await json("/api/ai"); } catch (e) { showError(e); return; }
  renderAI();
}

function renderAI() {
  const box = $("#ai-servers");
  box.replaceChildren();
  for (const srv of ai.servers) {
    const card = el("section", "ai-server" + (srv.available ? (srv.on ? " on" : " off") : " elsewhere"));
    const head = el("div", "ai-head");
    head.append(el("h3", "", srv.name));
    if (srv.available) {
      const lab = el("label", "switch"), box2 = el("input");
      box2.type = "checkbox";
      box2.checked = srv.on;
      box2.addEventListener("change", () => setAI({ server: srv.id, allow: box2.checked }));
      lab.append(box2, el("span", "", srv.on ? "On" : "Off"));
      head.append(lab);
    } else head.append(el("span", "badge", "For company engagements"));
    card.append(head, el("p", "", srv.what), el("p", "small", srv.where));

    const ul = el("ul", "ai-tools");
    for (const t of srv.tools) {
      const li = el("li");
      if (srv.available) {
        const lab = el("label"), cb = el("input");
        cb.type = "checkbox";
        cb.checked = !!t.allowed;
        cb.addEventListener("change", () => setAI({ server: srv.id, tool: t.name, allow: cb.checked }));
        lab.append(cb, el("code", "", t.name), el("span", "", t.what));
        li.append(lab);
      } else li.append(el("code", "", t.name), el("span", "", t.what));
      ul.append(li);
    }
    if (srv.available) {
      card.append(el("p", "label", "What it may do"), ul);
      card.append(el("p", "label", "Link Claude Code: run this once in a terminal"), codeBlock(srv.claude_code));
      const det = el("details", "other-clients");
      det.append(el("summary", "", "Other assistants (Claude Desktop, Cursor and others): add this to their MCP settings"), codeBlock(srv.config));
      card.append(det, el("p", "small", "Every call is logged: " + srv.log + "."));
    } else {
      // Not in Solo: folded, so the one that runs here leads.
      const det = el("details", "other-clients");
      det.append(el("summary", "", `Show what it can do (${srv.tools.length} tools)`), ul,
        el("p", "label", "Its server command, in an engagement"), codeBlock(srv.claude_code),
        el("p", "small", "Every call is logged: " + srv.log + "."));
      card.append(det);
    }
    box.append(card);
  }

  const names = Object.fromEntries(ai.servers.map((s) => [s.id, s.name]));
  const tb = $("#ai-activity tbody");
  tb.replaceChildren();
  for (const e of ai.activity) {
    const tr = el("tr"), a = e.arguments || {};
    const what = a.vendor ? `${a.vendor}${a.decision ? ": " + a.decision : ""}` : "";
    const when = e.at ? new Date(e.at).toLocaleString(undefined, { dateStyle: "medium", timeStyle: "short" }) : "";
    const result = e.refused ? "Refused: switched off" : e.failed ? "Failed" : "Done";
    tr.append(el("td", "", when), el("td", "", names[e.server] || e.server), el("td", "", e.tool), el("td", "", what),
      el("td", e.refused || e.failed ? "warn" : "", result));
    if (a.reason) tr.title = a.reason;
    tb.append(tr);
  }
  $("#ai-activity").hidden = !ai.activity.length;
  $("#ai-activity-note").textContent = ai.activity.length
    ? `The last ${ai.activity.length} of ${ai.calls} calls, newest first. The Workshop's sessions log to their engagement's own audit chain.`
    : "Nothing yet. When your AI uses a connection, each call shows here.";
}

function renderSettings() {
  $("#data-dir").textContent = state.data_dir || "";
  renderCurrency();
  renderAIConnections();
  renderConsent();
  renderUpdates();
}

// The person's currency: their region's unless they choose. Used where a statement doesn't say its own.
const CURRENCIES = ["USD", "EUR", "GBP", "CAD", "AUD", "NZD", "CHF", "JPY", "INR", "CNY", "HKD", "SGD", "SEK", "NOK", "DKK", "PLN", "CZK",
  "HUF", "RON", "ZAR", "BRL", "MXN", "KRW", "ILS", "AED", "TRY"];
function renderCurrency() {
  const sel = $("#currency");
  const name = (c) => { try { return new Intl.DisplayNames(undefined, { type: "currency" }).of(c); } catch (e) { return c; } };
  const auto = state.currency_auto;
  const opts = [["", auto ? `Automatic: ${name(auto)} (${auto}), from your region` : "Automatic: from your region (not known here)"]];
  const list = CURRENCIES.includes(state.currency_set) || !state.currency_set ? CURRENCIES : [state.currency_set, ...CURRENCIES];
  for (const c of list) opts.push([c, `${name(c)} (${c})`]);
  sel.replaceChildren(...opts.map(([v, t]) => Object.assign(el("option", "", t), { value: v })));
  sel.value = state.currency_set || "";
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
  if (state.updates_possible) {  // answered or not: Settings can always turn it on or off
    s.append(document.createTextNode(state.updates ? " New-version check: on. " : " New-version check: off. "));
    s.append(actionLink(state.updates ? "Turn it off" : "Turn it on", () =>
      json("/api/updates", { method: "POST", body: { check: !state.updates } }).then((s2) => { state = s2; renderUpdates(); }, showError)));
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
  s.append(actionLink(state.telemetry ? "Turn it off" : "Turn it on", () =>
    json("/api/telemetry", { method: "POST", body: { consent: !state.telemetry } }).then((s2) => { state = s2; renderConsent(); relay(); }, showError)));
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
  // A decision, from one of the buttons: the person's own, or their AI's suggestion they accept.
  const decide = (b, body) => busy(b, async () => {
    state = await json("/api/decide", { method: "POST", body });
    renderTools();
  });
  for (const t of tools) {
    const li = el("li", "tool " + (t.decision || "") + (t.website_only ? " website-only" : ""));
    const h = el("h3", "", t.vendor);
    if (PATH_WORDS[t.path]) h.append(el("span", "path", PATH_WORDS[t.path]));
    const meta = el("div", "meta", (t.category ? t.category + ". " : "") + (t.added ? "Added by you." : t.evidence || ""));
    const ask = el("div", "ask");
    for (const [d, label] of [["include", "Include"], ["exclude", "Skip"], ["personal", "Personal"]]) {
      const b = button("", label, () => decide(b, { vendor: t.vendor, decision: d }));
      b.setAttribute("aria-pressed", String(t.decision === d));
      ask.append(b);
    }
    li.append(h, ask, meta);
    // The person's own AI's suggestion (optum-audit mcp): shown with its reason; only the person decides.
    const p = t.proposal;
    if (p && p.decision !== t.decision) {
      const words = { include: "include it", exclude: "skip it", personal: "mark it personal" };
      const ai = el("div", "ai-suggestion", `Your AI suggests: ${words[p.decision] || p.decision}. ${p.reason || ""}` +
                    (t.sensitive ? " (This one involves money, people or security: worth a second look.)" : ""));
      const ok = button("", "Accept", () => decide(ok, { vendor: t.vendor, decision: p.decision, by: "ai" }));
      ai.append(" ", ok);
      li.append(ai);
    } else if (t.decided_by) {
      li.append(el("div", "ai-suggestion done", "Decided by " + t.decided_by + "."));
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
    const li = el("li");
    const rm = button("", "Remove", () => busy(rm, async () => {
      state = await json("/api/statement/remove", { method: "POST", body: { name: s.name } });
      renderStatements();
    }));
    li.append(el("span", "", `${s.name}: ${s.rows} rows`), rm);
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
  for (const f of rep.files) files.append(actionLink(f.label, () => download(f.name).catch(showError)));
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
  wireAssistant();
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
  $("#currency").addEventListener("change", async (e) => {
    try { state = await json("/api/currency", { method: "POST", body: { currency: e.target.value } }); } catch (err) { showError(err); }
    renderCurrency();
  });
  $("#dash-go").addEventListener("click", () => go("audit"));
  addEventListener("hashchange", () => go(location.hash.replace(/^#\//, "")));
  if (state.report) { renderResults(state.report); show("results"); }
  else if (state.scanned) { renderTools(); show("review"); }
  else show("start");
  go(location.hash.replace(/^#\//, ""));
});
