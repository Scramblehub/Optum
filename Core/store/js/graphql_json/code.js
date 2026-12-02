// graphql_json: Optum's own client for a GraphQL API (in-house), for Node. Copied into generated services.
class GraphQLRefused extends Error {}

// One operation; the whole answer ({data: ...}), or GraphQLRefused when it holds errors (a refusal
// comes back as HTTP 200, so the status alone would take it for success).
async function graphql_json(url, body, { auth = null, headers = null } = {}) {
  const h = { "Content-Type": "application/json", ...(headers || {}) };
  if (auth) h.Authorization = "Basic " + Buffer.from(`${auth[0]}:${auth[1]}`).toString("base64");
  const r = await fetch(url, { method: "POST", headers: h, body: JSON.stringify(body), signal: AbortSignal.timeout(60000) });
  if (!r.ok) throw new Error(`POST ${new URL(url).pathname}: HTTP ${r.status}`);
  const text = await r.text();
  const answer = text ? JSON.parse(text) : {};
  if (answer && Array.isArray(answer.errors) && answer.errors.length) throw new GraphQLRefused(answer.errors.map((e) => e.message || JSON.stringify(e)).join("; "));
  return answer;
}
