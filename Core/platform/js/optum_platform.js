// optum_platform for Node: the platform standards generated JavaScript services run on, as the Python
// platform (Core/platform/python/optum_platform) gives them: every write in a transaction, work done
// once per key (claims, with the same lease), and an append-only, hash-chained audit with no email in
// it. The same tables and the same SQL, so a service can move between the two languages without a
// migration. Postgres through `pg` (npm install pg), which the service's deployment provides.
//
// A proof of concept: what generated services use (transactions, claims, drafts, the audit), checked
// by tests/tools/check_generate_js.py against a stand-in database; not yet run against Postgres.
"use strict";
const crypto = require("node:crypto");

const PLATFORM_SCHEMA = `
create table if not exists platform_migrations (version integer primary key, name text not null,
                                                applied_at timestamptz not null default now());
create table if not exists platform_audit (
  seq bigint primary key, at text not null, actor text not null, action text not null,
  subject text not null, detail jsonb not null, prev text not null, hash text not null);
create table if not exists platform_people (
  ref text primary key, identity text unique not null, created_at timestamptz not null default now());
create table if not exists platform_idempotency (
  key text primary key, state text not null check (state in ('started', 'done')),
  started_at timestamptz not null default now(), finished_at timestamptz, result jsonb);
`;
const EMAIL = /[A-Za-z0-9._%+'-]+@[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)+/g;
const LEASE_SECONDS = 120; // a claim left 'started' this long (its holder died) may be taken over

const now = () => new Date().toISOString().replace(/\.\d{3}Z$/, "Z");

// JSON with keys sorted and no spaces, as Python's json.dumps(sort_keys=True, separators=(",", ":")).
function canonical(v) {
  if (Array.isArray(v)) return "[" + v.map(canonical).join(",") + "]";
  if (v && typeof v === "object") return "{" + Object.keys(v).sort().map((k) => JSON.stringify(k) + ":" + canonical(v[k])).join(",") + "}";
  return JSON.stringify(v === undefined ? null : v);
}

// The hash optum audit uses: SHA-256 of prev + the entry without its hash.
function entryHash(entry) {
  const body = { ...entry };
  delete body.hash;
  return crypto.createHash("sha256").update((entry.prev || "") + canonical(body), "utf8").digest("hex");
}

class Tx {
  constructor(client, actor) {
    this.client = client;
    this.actor = actor;
  }

  execute(sql, params) {
    return this.client.query(sql, params);
  }

  // A person's reference for an identity (an email): random, kept in platform_people, never in the
  // audit; forgetting the person deletes the row, and nothing derives the reference again.
  async person(identity) {
    const ref = crypto.randomBytes(8).toString("hex");
    await this.client.query("insert into platform_people (ref, identity) values ($1, $2) on conflict (identity) do nothing", [ref, identity.trim().toLowerCase()]);
    const { rows } = await this.client.query("select ref from platform_people where identity = $1", [identity.trim().toLowerCase()]);
    return "person:" + rows[0].ref;
  }

  async pseudonymise(v) {
    if (typeof v === "string") {
      let out = v;
      for (const m of v.match(EMAIL) || []) out = out.split(m).join(await this.person(m));
      return out;
    }
    if (Array.isArray(v)) return Promise.all(v.map((x) => this.pseudonymise(x)));
    if (v && typeof v === "object") {
      const o = {};
      for (const [k, x] of Object.entries(v)) o[k] = await this.pseudonymise(x);
      return o;
    }
    return v;
  }

  // An append-only, hash-chained audit entry, written in this transaction.
  async audit(action, subject, before = null, after = null, extra = {}) {
    [subject, before, after, extra] = await Promise.all([subject, before, after, extra].map((x) => this.pseudonymise(x)));
    await this.client.query("lock table platform_audit in share row exclusive mode");
    const { rows } = await this.client.query("select seq, hash from platform_audit order by seq desc limit 1");
    const last = rows[0];
    const entry = { seq: last ? Number(last.seq) + 1 : 1, at: now(), actor: this.actor, action, subject,
                    detail: { before, after, ...extra }, prev: last ? last.hash : "" };
    entry.hash = entryHash(entry);
    await this.client.query("insert into platform_audit (seq, at, actor, action, subject, detail, prev, hash) values ($1, $2, $3, $4, $5, $6, $7, $8)",
                            [entry.seq, entry.at, entry.actor, entry.action, entry.subject, JSON.stringify(entry.detail), entry.prev, entry.hash]);
    return entry;
  }
}

class Claim {
  constructor(platform, key, actor, state, result = null) {
    Object.assign(this, { platform, key, actor, result, mine: state === "mine", busy: state === "busy", done: state === "done" });
  }

  // The work is done: later duplicates get this result instead of doing it again.
  finish(result) {
    return this.platform.transaction(this.actor, async (tx) => {
      await tx.execute("update platform_idempotency set state = 'done', finished_at = now(), result = $1 where key = $2", [JSON.stringify(result), this.key]);
      await tx.audit("idempotent_done", this.key, "started", "done", { result });
    });
  }

  // The work failed: free the key so the sender's retry can do it.
  release(reason) {
    return this.platform.transaction(this.actor, async (tx) => {
      await tx.execute("delete from platform_idempotency where key = $1 and state = 'started'", [this.key]);
      await tx.audit("idempotent_release", this.key, "started", null, { reason });
    });
  }
}

class Platform {
  // pool: a pg.Pool (or anything with connect() giving clients with query() and release()).
  constructor(pool, { service } = {}) {
    this.pool = pool;
    this.service = service;
    this.ready = pool.query(PLATFORM_SCHEMA);
  }

  // Every write in a transaction: all of it lands, or none of it does.
  async transaction(actor, work) {
    await this.ready;
    const client = await this.pool.connect();
    try {
      await client.query("begin");
      const out = await work(new Tx(client, actor));
      await client.query("commit");
      return out;
    } catch (e) {
      await client.query("rollback");
      throw e;
    } finally {
      client.release();
    }
  }

  // Claim `key` for doing its work once: mine (do it, then finish()), busy (another worker has it), done.
  claim(key, actor) {
    return this.transaction(actor, async (tx) => {
      const got = await tx.execute("insert into platform_idempotency (key, state) values ($1, 'started') on conflict (key) do nothing returning key", [key]);
      if (got.rows.length) {
        await tx.audit("idempotent_claim", key, null, "started");
        return new Claim(this, key, actor, "mine");
      }
      const { rows } = await tx.execute(
        "select state, result, started_at < now() - make_interval(secs => $1) as stale from platform_idempotency where key = $2 for update", [LEASE_SECONDS, key]);
      if (rows[0].state === "done") return new Claim(this, key, actor, "done", rows[0].result);
      if (rows[0].stale) {
        await tx.execute("update platform_idempotency set started_at = now() where key = $1", [key]);
        await tx.audit("idempotent_takeover", key, "started (stale)", "started");
        return new Claim(this, key, actor, "mine");
      }
      return new Claim(this, key, actor, "busy");
    });
  }

  // The service's migrations (NNNN_name.up.sql in a folder) not applied yet, in order, each in a
  // transaction with its record in platform_migrations (as the Python platform's migrate()).
  async migrate(folder, actor = "platform") {
    const fs = require("node:fs");
    const path = require("node:path");
    await this.ready;
    const files = fs.readdirSync(folder).filter((f) => /^\d+_.*\.up\.sql$/.test(f)).sort();
    const { rows } = await this.pool.query("select coalesce(max(version), 0) as v from platform_migrations");
    let applied = 0;
    for (const f of files) {
      const v = parseInt(f, 10);
      if (v <= Number(rows[0].v)) continue;
      await this.transaction(actor, async (tx) => {
        await tx.execute(fs.readFileSync(path.join(folder, f), "utf8"));
        await tx.execute("insert into platform_migrations (version, name) values ($1, $2)", [v, f.replace(/\.up\.sql$/, "")]);
        await tx.audit("migration_applied", f, null, v);
      });
      applied += 1;
    }
    return applied;
  }

  // A write a shadow run would have made (generated services: generated_drafts).
  draft(actor, caseId, step, operation, payload) {
    return this.transaction(actor, (tx) =>
      tx.execute("insert into generated_drafts (case_id, step, operation, payload) values ($1, $2, $3, $4)", [String(caseId), step, operation, JSON.stringify(payload)]));
  }
}

module.exports = { Platform, Claim, Tx, entryHash, canonical, PLATFORM_SCHEMA, LEASE_SECONDS };
