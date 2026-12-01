// A plain HTTP server the fetch client talks to (it only answers; it makes no requests).
const http = require("http");
http.createServer((req, res) => { req.resume(); res.end("ok"); }).listen(9131, "127.0.0.1");
