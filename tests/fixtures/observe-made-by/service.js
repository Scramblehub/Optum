// The Node side: receives invoices, and posts each to the Python ledger.
const http = require("http");

function saveInvoice(invoice, done) {
  const body = JSON.stringify(invoice);
  const req = http.request({ host: "127.0.0.1", port: 8902, path: "/ledger", method: "POST",
                             headers: { "Content-Type": "application/json", "Content-Length": Buffer.byteLength(body) } },
                           (res) => { res.resume(); res.on("end", done); });
  req.end(body);
}

function handleInvoice(req, res) {
  let data = "";
  req.on("data", (c) => (data += c));
  req.on("end", () => saveInvoice(JSON.parse(data), () => { res.end('{"ok":true}'); }));
}

http.createServer(handleInvoice).listen(8901, "127.0.0.1");
