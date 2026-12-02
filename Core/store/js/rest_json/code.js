// rest_json: Optum's own client for a JSON REST API (in-house), for Node. Copied into generated services.
async function rest_json(method, url, { auth = null, body = null, params = null, headers = null } = {}) {
  const u = new URL(url);
  for (const [k, v] of Object.entries(params || {})) u.searchParams.append(k, String(v));
  const h = { ...(headers || {}) };
  if (auth) h.Authorization = "Basic " + Buffer.from(`${auth[0]}:${auth[1]}`).toString("base64");
  if (body !== null && body !== undefined) h["Content-Type"] = "application/json";
  const r = await fetch(u, { method, headers: h, body: body === null || body === undefined ? undefined : JSON.stringify(body),
                             signal: AbortSignal.timeout(60000) });
  if (!r.ok) throw new Error(`${method} ${u.pathname}: HTTP ${r.status}`);
  const text = await r.text();
  return text ? JSON.parse(text) : null;
}
