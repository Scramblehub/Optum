// Two servers: invoices answer slowly, customers quickly, so overlapping calls finish out of order.
const http = require("node:http");
http.createServer((req, res) => { req.resume(); setTimeout(() => res.end("ok"), 40); }).listen(9151, "127.0.0.1");
http.createServer((req, res) => { req.resume(); setTimeout(() => res.end("ok"), 2); }).listen(9152, "127.0.0.1");
