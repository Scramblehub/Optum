"""Living beside a kept SaaS: the adapter toolkit (docs/plans/kept-services.md).

    from optum_platform import Platform
    from optum_platform.kept import Kept, call_with_backoff, contract_diff, version_warnings

    kept = Kept(platform, system="shop", actor="orders-service")
    if kept.inbox("evt_123"):                    # a webhook: a hint, deduped by event id
        kept.reconcile("orders", fetch, handle)  # ...the changed-since pass is the source of truth
    kept.wrote("orders", "41", {"status": "completed"})   # the owned service's own write: its echo is skipped
    with kept.saga("refund order 41") as saga:   # several objects: each step with its undo
        saga.step(lambda: ..., undo=lambda: ...)
    kept.spend(1)                                # a daily budget (Xero's 5,000 calls): refused past it

What the vendor's API can't promise (webhooks delivered once and in order, a retry landing once, a
write not echoing back), the adapter makes true. Each piece is proved by testco/kept_drills.py.
"""
import contextlib
import datetime
import email.utils
import json
import random
import time

KEPT_SCHEMA = """
create table if not exists platform_kept_inbox (
  system text not null, event_id text not null, received_at timestamptz not null default now(),
  primary key (system, event_id));
create table if not exists platform_kept_cursor (
  system text not null, resource text not null, high_water text not null, updated_at timestamptz not null default now(),
  primary key (system, resource));
create table if not exists platform_kept_echo (
  system text not null, resource text not null, record_id text not null, fingerprint text not null,
  fields jsonb not null, written_at timestamptz not null default now(), primary key (system, resource, record_id, fingerprint));
create table if not exists platform_kept_budget (
  system text not null, day date not null, used integer not null default 0, primary key (system, day));
"""
ECHO_WINDOW_SECONDS = 3600  # own writes remembered this long
ECHO_SLACK_SECONDS = 60     # an echo's modified time is at most this long after the write: later, someone else changed it


class Refused(Exception):
    """The toolkit won't do it: a budget spent, a contract broken. Says why."""


class Kept:
    def __init__(self, platform, system, actor, daily_budget=None, echo_slack=ECHO_SLACK_SECONDS):
        self.platform, self.system, self.actor, self.daily_budget = platform, system, actor, daily_budget
        self.echo_slack = echo_slack
        with platform.connect() as conn:
            conn.execute(KEPT_SCHEMA)

    # ------------------------------------------------------------------ webhooks: hints, deduped
    def inbox(self, event_id):
        """True the first time an event id arrives, False for every repeat (at-least-once delivery)."""
        with self.platform.transaction(self.actor) as tx:
            got = tx.execute("insert into platform_kept_inbox (system, event_id) values (%s, %s) on conflict do nothing "
                             "returning event_id", (self.system, str(event_id))).fetchone()
            return got is not None

    # ------------------------------------------------------------------ reconcile: the source of truth
    def reconcile(self, resource, fetch, handle, overlap_seconds=60, start="1970-01-01T00:00:00Z"):
        """One changed-since pass. fetch(since_iso) yields (record_id, updated_at_iso, record); handle
        (record_id, record) applies it and must be idempotent. The cursor moves to the newest
        updated_at seen; the next pass starts `overlap_seconds` before it, for sources that are only
        eventually consistent (a record updated just before the pass may show up late). The owned
        service's own writes (echoes) are skipped. Returns {seen, handled, echoes, since, cursor}."""
        with self.platform.connect() as conn:
            row = conn.execute("select high_water from platform_kept_cursor where system = %s and resource = %s",
                               (self.system, resource)).fetchone()
        since = row[0] if row else start
        if row:
            since = _iso(_parse(since) - datetime.timedelta(seconds=overlap_seconds))
        seen = handled = echoes = 0
        high = row[0] if row else start
        for record_id, updated_at, record in fetch(since):
            seen += 1
            if self.is_echo(resource, record_id, record, updated_at):
                echoes += 1
            else:
                handle(record_id, record)
                handled += 1
            if _parse(updated_at) > _parse(high):
                high = updated_at
        with self.platform.transaction(self.actor) as tx:
            tx.execute("insert into platform_kept_cursor (system, resource, high_water) values (%s, %s, %s) "
                       "on conflict (system, resource) do update set high_water = excluded.high_water, updated_at = now()",
                       (self.system, resource, high))
            tx.audit("kept_reconciled", f"{self.system} {resource}", before={"since": since},
                     after={"cursor": high, "seen": seen, "handled": handled, "echoes": echoes})
        return {"seen": seen, "handled": handled, "echoes": echoes, "since": since, "cursor": high}

    # ------------------------------------------------------------------ echoes: own writes coming back
    def wrote(self, resource, record_id, fields):
        """The owned service wrote these fields to this record: when the record comes back carrying
        exactly them, and modified no later than just after the write, it's the write's echo."""
        with self.platform.transaction(self.actor) as tx:
            tx.execute("insert into platform_kept_echo (system, resource, record_id, fingerprint, fields) values (%s, %s, %s, %s, %s) "
                       "on conflict (system, resource, record_id, fingerprint) do update set written_at = now()",
                       (self.system, resource, str(record_id), fingerprint(fields), json.dumps(sorted(fields))))

    def is_echo(self, resource, record_id, record, updated_at):
        """Only an echo if nothing else changed: the written fields match, and the record's modified
        time is within ECHO_SLACK_SECONDS of the write. A person's edit afterwards moves the modified
        time on, so it's handled, never skipped (skipping it would lose it: the cursor moves past)."""
        with self.platform.connect() as conn:
            marks = conn.execute("select fingerprint, fields, extract(epoch from written_at) from platform_kept_echo "
                                 "where system = %s and resource = %s and record_id = %s and written_at > now() - make_interval(secs => %s)",
                                 (self.system, resource, str(record_id), ECHO_WINDOW_SECONDS)).fetchall()
        at = _parse(updated_at).timestamp()
        for fp, fields, written in marks:
            if fingerprint({f: record.get(f) for f in fields}) == fp and at <= float(written) + self.echo_slack:
                return True
        return False

    # ------------------------------------------------------------------ a daily budget
    def spend(self, calls=1):
        """Count calls against the day's budget (UTC); refuse, saying so, past it."""
        if self.daily_budget is None:
            return None
        with self.platform.transaction(self.actor) as tx:
            used = tx.execute("insert into platform_kept_budget (system, day, used) values (%s, current_date, %s) "
                              "on conflict (system, day) do update set used = platform_kept_budget.used + excluded.used "
                              "returning used", (self.system, calls)).fetchone()[0]
            if used > self.daily_budget:
                tx.execute("update platform_kept_budget set used = used - %s where system = %s and day = current_date",
                           (calls, self.system))
        if used > self.daily_budget:
            raise Refused(f"{self.system}: the day's budget of {self.daily_budget} calls is spent; the rest waits for tomorrow")
        return self.daily_budget - used

    # ------------------------------------------------------------------ sagas
    @contextlib.contextmanager
    def saga(self, name):
        """Steps across objects, each with its undo. If a step fails, the steps done are undone in
        reverse, and both the failure and each undo are audited; the error is raised again."""
        s = _Saga()
        try:
            yield s
        except Exception as e:  # noqa: BLE001
            undone, failed_undo = [], []
            for label, undo in reversed(s.done):
                try:
                    undo()
                    undone.append(label)
                except Exception as ue:  # noqa: BLE001
                    failed_undo.append(f"{label}: {type(ue).__name__}: {ue}")
            with self.platform.transaction(self.actor) as tx:
                tx.audit("kept_saga_compensated", name, before={"done": [lbl for lbl, _ in s.done]},
                         after={"undone": undone, "undo_failed": failed_undo}, error=f"{type(e).__name__}: {e}")
            raise
        with self.platform.transaction(self.actor) as tx:
            tx.audit("kept_saga_done", name, after={"steps": [lbl for lbl, _ in s.done]})


class _Saga:
    def __init__(self):
        self.done = []

    def step(self, do, undo, label=None):
        result = do()
        self.done.append((label or f"step {len(self.done) + 1}", undo))
        return result


# ---------------------------------------------------------------------- calls with backoff

class RateLimited(Exception):
    pass


def retry_after_seconds(headers, now=None):
    """How long the vendor asks us to wait: Retry-After (seconds or an HTTP date), or a reset time
    (X-RateLimit-Reset as epoch seconds). None if it doesn't say."""
    h = {k.lower(): v for k, v in (headers or {}).items()}
    if "retry-after" in h:
        v = str(h["retry-after"]).strip()
        if v.replace(".", "", 1).isdigit():
            return float(v)
        try:
            when = email.utils.parsedate_to_datetime(v)
            return max(0.0, when.timestamp() - (now if now is not None else time.time()))
        except (TypeError, ValueError):
            return None
    if "x-ratelimit-reset" in h and str(h["x-ratelimit-reset"]).isdigit():
        return max(0.0, int(h["x-ratelimit-reset"]) - (now if now is not None else time.time()))
    return None


def near_limit(headers):
    """True when the vendor says the bucket is nearly empty: Shopify's X-Shopify-Shop-Api-Call-Limit
    ("39/40"), or X-RateLimit-Remaining at 0 or 1."""
    h = {k.lower(): v for k, v in (headers or {}).items()}
    if "x-shopify-shop-api-call-limit" in h:
        used, _, cap = str(h["x-shopify-shop-api-call-limit"]).partition("/")
        if used.isdigit() and cap.isdigit():
            return int(used) >= int(cap) - 1
    if "x-ratelimit-remaining" in h and str(h["x-ratelimit-remaining"]).isdigit():
        return int(h["x-ratelimit-remaining"]) <= 1
    return False


def call_with_backoff(fn, attempts=6, base=0.5, ceiling=60.0, sleep=time.sleep, jitter=random.random):
    """Call fn() -> (status, headers, body). 429 and 503 are retried, waiting what the vendor asks
    (Retry-After, a reset time) or else an exponential delay with jitter, never over `ceiling`.
    A response near the limit pauses before returning, so the next call doesn't hit it. Raises
    RateLimited after `attempts`. Returns (status, headers, body, waited_seconds)."""
    waited = 0.0
    for attempt in range(attempts):
        status, headers, body = fn()
        if status not in (429, 503):
            if near_limit(headers):
                pause = min(ceiling, base)
                sleep(pause)
                waited += pause
            return status, headers, body, waited
        asked = retry_after_seconds(headers)
        pause = min(ceiling, asked if asked is not None else base * (2 ** attempt) * (1 + jitter()))
        sleep(pause)
        waited += pause
    raise RateLimited(f"still limited after {attempts} attempts ({waited:.1f} s waited)")


# ---------------------------------------------------------------------- contracts and versions

def _shape(v):
    if isinstance(v, bool):
        return "boolean"
    if isinstance(v, (int, float)):
        return "number"
    if isinstance(v, str):
        return "string"
    if v is None:
        return "null"
    if isinstance(v, list):
        return "array"
    return "object"


def contract_diff(contract, response, statuses=None, status_field="status"):
    """A response against its recorded contract ({field: type}, from optum infer): fields missing,
    types changed, fields new, and a status value never seen before. Empty when it matches."""
    out = []
    for field, kind in contract.items():
        if field not in response:
            out.append(f"missing: {field}")
        elif response[field] is not None and kind != _shape(response[field]):
            out.append(f"type changed: {field} was {kind}, now {_shape(response[field])}")
    for field in response:
        if field not in contract:
            out.append(f"new field: {field}")
    if statuses is not None and status_field in response and response[status_field] not in statuses:
        out.append(f"new status: {response[status_field]}")
    return out


def version_warnings(headers, pinned=None, version_header="x-shopify-api-version"):
    """What the response says about the API's future: a Sunset or Deprecation header, or a version
    other than the one pinned (Shopify answers with the oldest supported version when the pinned one
    has expired: a silent change of behaviour)."""
    h = {k.lower(): v for k, v in (headers or {}).items()}
    out = []
    if "sunset" in h:
        out.append(f"sunset: {h['sunset']}")
    if "deprecation" in h:
        out.append(f"deprecated: {h['deprecation']}")
    if pinned and version_header in h and str(h[version_header]) != pinned:
        out.append(f"version {h[version_header]} answered, {pinned} pinned: the pinned version has expired")
    return out


# ---------------------------------------------------------------------- helpers

def fingerprint(record):
    """A record's content, stable across key order: what an echo is recognised by."""
    import hashlib
    return hashlib.sha256(json.dumps(record, sort_keys=True, separators=(",", ":"), default=str).encode()).hexdigest()[:24]


def _parse(iso):
    return datetime.datetime.fromisoformat(str(iso).replace("Z", "+00:00"))


def _iso(dt):
    return dt.astimezone(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
