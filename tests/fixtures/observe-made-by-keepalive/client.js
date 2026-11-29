// Node keep-alive: one pooled socket (an http.Agent with keepAlive), reused by requests that different
// functions make. The second and later requests ride a socket somebody else created, and Node writes
// them from a process.nextTick, with none of the caller's frames on the stack.
// Each function makes its request inline (no shared helper), so the function that made it is the
// nearest of the program's own frames at http.request().
// A pause between requests (the next one made from a timer) lets the socket go back to the pool first,
// as it does in a real program; a request made while the socket is still busy waits in the agent's queue
// (see docs/notes/2026-11-28-made-by-tls-keepalive-asyncio.md).
const http = require("http");
const agent = new http.Agent({ keepAlive: true });
const opts = (path) => ({ host: "127.0.0.1", port: 9121, path, agent });
const pause = (fn) => setTimeout(fn, 30);

function fetchUsers(next) {
  http.get(opts("/users"), (res) => { res.resume(); res.on("end", () => pause(next)); });
}

function fetchOrders(next) {
  http.get(opts("/orders"), (res) => { res.resume(); res.on("end", () => pause(next)); });
}

function fetchStock(next) {
  http.get(opts("/stock"), (res) => { res.resume(); res.on("end", () => pause(next)); });
}

// users, orders, stock, users, orders, stock: every request after the first reuses the one socket.
fetchUsers(() => fetchOrders(() => fetchStock(() => fetchUsers(() => fetchOrders(() => fetchStock(() => agent.destroy()))))));
