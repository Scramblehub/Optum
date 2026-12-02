#!/usr/bin/env python3
"""Claims are fenced (Core/platform, python and js): each claim carries its generation, a takeover of a
stale claim raises it, and only the current generation's holder can finish, release or renew. Worker
A claims, its lease runs out, B takes over: A's release frees nothing (B still holds the key, a third
worker is told busy), A's finish is refused with ClaimLost and the record it would have written with
it doesn't land, A can't renew; B renews and finishes, with its record, and a duplicate after gets
B's result. Run on the real Claim code of both languages, against a stand-in for the claims table
that answers the platform's statements (the drills prove the SQL on Postgres:
testco/platform_drills.py idempotency).

    check_claim_fencing.py OPTUM_BINARY"""
import contextlib
import copy
import json
import os
import shutil
import subprocess
import sys
import tempfile
import types

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.modules.setdefault("psycopg", types.ModuleType("psycopg"))
sys.modules.setdefault("psycopg.sql", types.ModuleType("psycopg.sql"))
sys.path.insert(0, os.path.join(ROOT, "Core", "platform", "python"))
import optum_platform  # noqa: E402

fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731


class Rows:
    def __init__(self, rows):
        self.rows = rows

    def fetchone(self):
        return self.rows[0] if self.rows else None


class Table:
    """platform_idempotency, for the statements claims make; a clock that can be moved on."""

    def __init__(self):
        self.rows, self.now, self.audit = {}, 0.0, []

    def execute(self, sql, p):
        s = " ".join(sql.split())
        key = p[0] if s.startswith(("insert", "select")) else None
        if s.startswith("insert into platform_idempotency"):
            if key in self.rows:
                return Rows([])
            self.rows[key] = {"state": "started", "result": None, "started": self.now, "generation": 1}
            return Rows([(1,)])
        if s.startswith("select state, result, started_at <"):
            r = self.rows[p[1]]
            return Rows([(r["state"], r["result"], r["started"] < self.now - p[0])])
        fenced = "and generation =" in s
        if s.startswith("update platform_idempotency set started_at = now(), generation = generation + 1"):
            r = self.rows[p[0]]
            r["started"], r["generation"] = self.now, r["generation"] + 1
            return Rows([(r["generation"],)])
        if s.startswith("update platform_idempotency set state = 'done'"):
            result, key, gen = p
            r = self.rows.get(key)
            if not r or r["state"] != "started" or (fenced and r["generation"] != gen):
                return Rows([])
            r["state"], r["result"] = "done", json.loads(result)
            return Rows([(key,)])
        if s.startswith("delete from platform_idempotency"):
            key = p[0]
            r = self.rows.get(key)
            if not r or r["state"] != "started" or (fenced and r["generation"] != p[1]):
                return Rows([])
            del self.rows[key]
            return Rows([(key,)])
        if s.startswith("update platform_idempotency set started_at = now() where"):
            r = self.rows.get(p[0])
            if not r or r["state"] != "started" or (fenced and r["generation"] != p[1]):
                return Rows([])
            r["started"] = self.now
            return Rows([(p[0],)])
        raise AssertionError("a statement the stand-in doesn't know: " + s)


class FakeTx:
    def __init__(self, table):
        self.table = table

    def execute(self, sql, params=None):
        return self.table.execute(sql, params)

    def audit(self, action, subject, before=None, after=None, **extra):
        self.table.audit.append((action, subject))


class FakePlatform(optum_platform.Platform):
    def __init__(self, table):
        self.table = table

    @contextlib.contextmanager
    def transaction(self, actor):
        saved = copy.deepcopy((self.table.rows, self.table.audit))
        try:
            yield FakeTx(self.table)
        except BaseException:
            self.table.rows, self.table.audit = saved  # rolled back
            raise


# Python.
t = Table()
p = FakePlatform(t)
a = p.claim("event e1", "worker-a")
check(a.mine and a.generation == 1, "A claims, generation 1")
t.now += optum_platform.LEASE_SECONDS + 1
b = p.claim("event e1", "worker-b")
check(b.mine and b.generation == 2, f"B takes the stale claim over, generation 2: {b.generation}")
a.release("A gave up late")
check(t.rows.get("event e1", {}).get("generation") == 2, "A's late release frees nothing")
check(("idempotent_release_lost", "event e1") in t.audit, "A's late release is audited as lost")
check(p.claim("event e1", "worker-c").busy, "a third worker is told busy: B still holds it")
try:
    a.finish({"by": "A"}, also=lambda tx: tx.audit("case_handled", "order 1"))
    check(False, "A's finish after the takeover is refused")
except optum_platform.ClaimLost:
    pass
check(t.rows["event e1"]["state"] == "started" and ("case_handled", "order 1") not in t.audit, "A's finish and its record didn't land")
try:
    a.renew()
    check(False, "A can't renew a claim it lost")
except optum_platform.ClaimLost:
    pass
b.renew()
b.finish({"by": "B"}, also=lambda tx: tx.audit("case_handled", "order 1"))
check(t.audit.count(("case_handled", "order 1")) == 1, "B's record lands with its finish")
dup = p.claim("event e1", "worker-d")
check(dup.done and dup.result == {"by": "B"}, f"a duplicate gets B's result: {dup.result}")

# JavaScript: the same, on the real Claim, against the same statements.
NODE = shutil.which("node")
if NODE:
    with tempfile.TemporaryDirectory() as d:
        runner = os.path.join(d, "fence.js")
        open(runner, "w").write(r'''
const P = require(process.argv[2]);
const rows = {}; const audit = []; let now = 0;
const norm = (s) => s.replace(/\s+/g, " ").trim();
function exec(sql, p) {
  const s = norm(sql); const fenced = s.includes("and generation =");
  if (s.startsWith("insert into platform_idempotency")) {
    if (rows[p[0]]) return { rows: [] };
    rows[p[0]] = { state: "started", result: null, started: now, generation: 1 };
    return { rows: [{ generation: "1" }] };  // pg gives bigints as strings
  }
  if (s.startsWith("select state, result, started_at <")) {
    const r = rows[p[1]]; return { rows: [{ state: r.state, result: r.result, stale: r.started < now - p[0] }] };
  }
  if (s.startsWith("update platform_idempotency set started_at = now(), generation = generation + 1")) {
    const r = rows[p[0]]; r.started = now; r.generation += 1; return { rows: [{ generation: String(r.generation) }] };
  }
  if (s.startsWith("update platform_idempotency set state = 'done'")) {
    const r = rows[p[1]];
    if (!r || r.state !== "started" || (fenced && r.generation !== p[2])) return { rows: [] };
    r.state = "done"; r.result = JSON.parse(p[0]); return { rows: [{ key: p[1] }] };
  }
  if (s.startsWith("delete from platform_idempotency")) {
    const r = rows[p[0]];
    if (!r || r.state !== "started" || (fenced && r.generation !== p[1])) return { rows: [] };
    delete rows[p[0]]; return { rows: [{ key: p[0] }] };
  }
  if (s.startsWith("update platform_idempotency set started_at = now() where")) {
    const r = rows[p[0]];
    if (!r || r.state !== "started" || (fenced && r.generation !== p[1])) return { rows: [] };
    r.started = now; return { rows: [{ key: p[0] }] };
  }
  throw new Error("a statement the stand-in doesn't know: " + s);
}
class FakePlatform extends P.Platform {
  constructor() { super({ query: async () => ({}) }); }
  async transaction(actor, work) {
    const saved = JSON.stringify([rows, audit]);
    const tx = { execute: async (s, p) => exec(s, p), audit: async (a, subj) => { audit.push([a, subj]); } };
    try { return await work(tx); } catch (e) {
      const [r, a] = JSON.parse(saved);
      for (const k of Object.keys(rows)) delete rows[k]; Object.assign(rows, r); audit.length = 0; audit.push(...a);
      throw e;
    }
  }
}
(async () => {
  const out = {}; const p = new FakePlatform();
  const a = await p.claim("event e1", "worker-a"); out.a = [a.mine, a.generation];
  now += P.LEASE_SECONDS + 1;
  const b = await p.claim("event e1", "worker-b"); out.b = [b.mine, b.generation];
  await a.release("late"); out.after_release = rows["event e1"] && rows["event e1"].generation;
  out.release_lost = audit.some(([x]) => x === "idempotent_release_lost");
  out.c_busy = (await p.claim("event e1", "worker-c")).busy;
  try { await a.finish({ by: "A" }, (tx) => tx.audit("case_handled", "order 1")); out.a_finish = "landed"; }
  catch (e) { out.a_finish = e instanceof P.ClaimLost ? "lost" : String(e); }
  out.a_record = audit.some(([x]) => x === "case_handled");
  try { await a.renew(); out.a_renew = "renewed"; } catch (e) { out.a_renew = e instanceof P.ClaimLost ? "lost" : String(e); }
  await b.renew();
  await b.finish({ by: "B" }, (tx) => tx.audit("case_handled", "order 1"));
  out.records = audit.filter(([x]) => x === "case_handled").length;
  const dup = await p.claim("event e1", "worker-d"); out.dup = [dup.done, dup.result];
  console.log(JSON.stringify(out));
})().catch((e) => { console.error(e); process.exit(1); });
''')
        r = subprocess.run([NODE, runner, os.path.join(ROOT, "Core", "platform", "js", "optum_platform.js")], capture_output=True, text=True)
        check(r.returncode == 0, f"the JavaScript run: {r.stderr[-400:]}")
        o = json.loads(r.stdout) if r.returncode == 0 else {}
        check(o.get("a") == [True, 1] and o.get("b") == [True, 2], f"js: A generation 1, B takes over with 2: {o}")
        check(o.get("after_release") == 2 and o.get("release_lost") and o.get("c_busy") is True, f"js: A's late release frees nothing: {o}")
        check(o.get("a_finish") == "lost" and o.get("a_record") is False and o.get("a_renew") == "lost", f"js: A's finish and renew refused: {o}")
        check(o.get("records") == 1 and o.get("dup") == [True, {"by": "B"}], f"js: B finishes, a duplicate gets its result: {o}")
else:
    print("claim fencing: node not found, the JavaScript half skipped")

print("claim fencing: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
