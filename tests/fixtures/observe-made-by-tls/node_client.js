// The Node side over TLS: posts each invoice to the HTTPS service (node's own OpenSSL: SSL_write), on a
// keep-alive agent, so the later requests ride the first one's TLS socket.
// Run as: node node_client.js CERT_DIR
const https = require("https");
const fs = require("fs");
const agent = new https.Agent({ keepAlive: true, ca: fs.readFileSync(process.argv[2] + "/cert.pem") });

function postInvoice(invoice, done) {
  const body = JSON.stringify(invoice);
  const req = https.request({ host: "127.0.0.1", port: 9111, path: "/ledger", method: "POST", agent,
                              headers: { "Content-Type": "application/json", "Content-Length": Buffer.byteLength(body) } },
                            (res) => { res.resume(); res.on("end", () => setTimeout(done, 30)); });
  req.end(body);
}

postInvoice({ total: 10 }, () => postInvoice({ total: 20 }, () => postInvoice({ total: 30 }, () => agent.destroy())));
