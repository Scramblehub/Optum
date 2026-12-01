// Requests made with fetch (undici): written later, from undici's own async code, when the function
// that called fetch is no longer on the stack. Three callers, one after another, on one keep-alive
// connection, so each request must be credited by the order the calls were made in.
const BASE = "http://127.0.0.1:9131";

async function pushInvoice(n) {
  const res = await fetch(`${BASE}/invoices`, { method: "POST", body: JSON.stringify({ n }) });
  return res.text();
}

async function pushRefund(n) {
  const res = await fetch(`${BASE}/refunds`, { method: "POST", body: JSON.stringify({ n }) });
  return res.text();
}

async function lookUp(n) {
  const res = await fetch(`${BASE}/customers/${n}`);
  return res.text();
}

async function main() {
  await pushInvoice(1);
  await lookUp(7);
  await pushRefund(1);
  await pushInvoice(2);
  await lookUp(8);
}

main();
