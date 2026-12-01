// fetch calls that overlap, to two servers: made-by's zero-code credit (the order calls were made in)
// can cross them; with the Node preload (optum_node_preload.js) each is credited exactly.
const INVOICES = "http://127.0.0.1:9151";
const CUSTOMERS = "http://127.0.0.1:9152";

async function pushInvoice(n) {
  const res = await fetch(`${INVOICES}/invoices`, { method: "POST", body: JSON.stringify({ n }) });
  return res.text();
}

async function lookUp(n) {
  const res = await fetch(`${CUSTOMERS}/customers/${n}`);
  return res.text();
}

async function pushRefund(n) {
  const res = await fetch(`${INVOICES}/refunds`, { method: "POST", body: JSON.stringify({ n }) });
  return res.text();
}

async function main() {
  await Promise.all([pushInvoice(1), lookUp(7), pushRefund(1), lookUp(8), pushInvoice(2), lookUp(9)]);
  await Promise.all([lookUp(10), pushInvoice(3)]);
}

main();
