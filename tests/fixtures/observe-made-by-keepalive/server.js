// A plain HTTP server the keep-alive client talks to (it only answers; it makes no requests).
const http = require("http");
http.createServer((req, res) => { req.resume(); res.end("ok"); }).listen(9121, "127.0.0.1");
