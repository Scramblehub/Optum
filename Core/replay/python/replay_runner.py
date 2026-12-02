#!/usr/bin/env python3
"""Runs a generated service against a mirror built from recordings (optum replay; docs/plans/phase3.md,
the what-if layer). Boundary code, like the tracers: it executes the service's own language, records
what the service does, and judges nothing (optum replay compare does that).

    replay_runner.py SERVICE_DIR MIRROR.json OUT.json

For each case in the mirror the service's run(case_id, event) is called with its clients replaced:
  - a read of the case record by id gets the case's recorded state (as the old component found it);
  - any other read gets a recorded response to the same call (same operation and arguments, and for
    HTTP the same query parameters; for RPC, the same positional arguments if no call matches
    exactly), or the case is "not covered". Where the same call was recorded more than once (a
    search before and after a record was created), the answer is the one recorded when the old
    component made that call for this case; failing that, the first recorded;
  - a write is captured, not made, and answers what the old component's matching write got back
    (its n-th write of that operation), so later steps can go on.
Nothing is sent anywhere. The platform is a stand-in (no database): replay is about behaviour.
"""
import importlib.util
import inspect
import json
import os
import sys
import types

READ_METHODS = ("search", "search_read", "search_count", "read", "fields_get", "name_search")


class Unanswered(Exception):
    """A read the recordings have no answer for."""


def canon(v):
    return json.dumps(v, sort_keys=True, separators=(",", ":"))


def bracket_query(params, prefix=""):
    """Nested query parameters as bracketed keys (where[0][value]=x), as they were recorded."""
    out = {}
    for k, v in (params.items() if isinstance(params, dict) else enumerate(params)):
        key = f"{prefix}[{k}]" if prefix else str(k)
        if isinstance(v, (dict, list)):
            out.update(bracket_query(v, key))
        else:
            out[key] = v if isinstance(v, str) else json.dumps(v) if not isinstance(v, (int, float)) else str(v)
    return out


def pick(found, at):
    """Of the responses recorded for one call (in time order), the one recorded at `at` or just before
    it (the old component's own call); without a time, the first."""
    if at is None:
        return found[0][1]
    best = None
    for t, result in found:
        if t <= at + 1e-6:
            best = result
    return best if best is not None else found[0][1]


def main():
    service_dir, mirror_path, out_path = sys.argv[1:4]
    mirror = json.load(open(mirror_path))
    # A stand-in platform (replay judges behaviour, not storage) and, if needed, requests.
    platform = types.ModuleType("optum_platform")
    platform.ClaimLost = type("ClaimLost", (Exception,), {})
    platform.Platform = type("Platform", (), {"__init__": lambda self, *a, **k: None, "migrate": lambda self: 1})
    sys.modules["optum_platform"] = platform
    try:
        import requests  # noqa: F401
    except ImportError:
        sys.modules["requests"] = types.ModuleType("requests")
    os.environ.update({"SERVICE_DSN": "replay", "MODE": "live"})
    for k in ("SHOP_USER", "SHOP_PASSWORD", "ACCOUNTING_DB", "ACCOUNTING_PASSWORD"):
        os.environ.setdefault(k, "replay")
    os.environ.setdefault("ACCOUNTING_UID", "0")
    spec = importlib.util.spec_from_file_location("service", os.path.join(service_dir, "service.py"))
    svc = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(svc)

    # Recorded reads, by exact call and by positional arguments only; each key's responses in time order.
    exact, loose = {}, {}
    rest_key = lambda op, path, query: canon([op, path] + ([query] if query else []))  # noqa: E731
    for r in sorted(mirror["reads"], key=lambda r: r.get("t", 0)):
        if r["rpc"]:
            vals = r["values"] or []
            exact.setdefault(canon([r["op"], vals]), []).append((r.get("t", 0), r["result"]))
            loose.setdefault(canon([r["op"], vals[:1]]), []).append((r.get("t", 0), r["result"]))
        else:
            exact.setdefault(rest_key(r["op"], r["path"], r.get("query")), []).append((r.get("t", 0), r["result"]))

    results = {}
    for case in mirror["cases"]:
        cid = case["id"]
        calls, written = [], {}
        old_writes, old_reads = {}, {}
        for c in case["old_calls"]:
            old_writes.setdefault(c["op"], []).append(c["result"])
            key = canon([c["op"], c["values"] or []]) if c["rpc"] else rest_key(c["op"], c["path"], c.get("query"))
            old_reads.setdefault(key, c["t"])  # when the old component made this read for this case

        def write_result(op):
            n = written.get(op, 0)
            written[op] = n + 1
            got = old_writes.get(op, [])
            return got[n] if n < len(got) else None

        def make_rpc(system):
            def call(model, method, args, kwargs=None):
                op = f"rpc {model}.{method}"
                calls.append({"system": system, "op": op, "values": [args] + ([kwargs] if kwargs else []),
                              "access": "read" if method in READ_METHODS else "write"})
                if method in READ_METHODS:
                    for key in (canon([op, [args] + ([kwargs] if kwargs else [])]), canon([op, [args]]), canon([op, [args, {}]])):
                        if key in exact:
                            return pick(exact[key], old_reads.get(key))
                    if canon([op, [args]]) in loose:
                        return pick(loose[canon([op, [args]])], None)
                    raise Unanswered(f"{op} {canon(args)[:120]}")
                return write_result(op)
            return call

        def make_rest(system):
            def call(method, path, body=None, params=None, headers=None):
                query = bracket_query(params) if params else None
                calls.append({"system": system, "op": method + " " + path, "path": path, "values": body,
                              "access": "read" if method == "GET" else "write", **({"query": query} if query else {})})
                if method == "GET":
                    if path.rstrip("/").endswith("/" + str(cid)) and not query:
                        return case["state"]
                    # Recorded under the operation's template ("GET /api/v1/Contact"), so match by path and query.
                    for key, found in exact.items():
                        k = json.loads(key)
                        if k[0].startswith("GET ") and k[1] == path and (k[2] if len(k) > 2 else None) == query:
                            return pick(found, old_reads.get(key))
                    raise Unanswered(f"GET {path}" + (f" {canon(query)[:120]}" if query else ""))
                ops = [c["op"] for c in case["old_calls"] if c["path"] == path and c["op"].startswith(method + " ")]
                return write_result(ops[0]) if ops else {}
            return call

        for name, fn in list(vars(svc).items()):
            if name.startswith("call_") and callable(fn):
                params = list(inspect.signature(fn).parameters)
                setattr(svc, name, make_rpc(name[5:]) if params[:2] == ["model", "method"] else make_rest(name[5:]))
        try:
            out = svc.run(cid, case["event"] or {})
            results[cid] = {"calls": calls, "result": out}
        except Unanswered as e:
            results[cid] = {"calls": calls, "not_covered": str(e)}
        except Exception as e:  # noqa: BLE001 (a case the service fails on is a finding)
            results[cid] = {"calls": calls, "error": f"{type(e).__name__}: {e}"}
    json.dump(results, open(out_path, "w"), indent=1)
    print(f"replayed {len(results)} cases -> {out_path}")


if __name__ == "__main__":
    main()
