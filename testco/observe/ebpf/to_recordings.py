#!/usr/bin/env python3
"""optum-observe's JSON lines (plaintext, on stdin) into recordings, with the recorder's own rules:
secrets redacted, personal data pseudonymised, before anything is written.

    sudo optum-observe --comm optumscenario | python3 testco/observe/ebpf/to_recordings.py OUT_DIR \\
        [--tool api.stripe.com=stripe]... [--deployment testco/deployment.json]

  OUT_DIR/<tool>.jsonl        HTTP exchanges, as the proxy records them, with "process" and "via"
  OUT_DIR/sql.jsonl           Postgres statements each process sent (their text; bound values never)
  OUT_DIR/processes.jsonl     connections and program starts
  OUT_DIR/files.jsonl         files read, written, renamed and deleted (paths only, pseudonymised)
  OUT_DIR/stats.json          the observer's counts (drops, bytes not copied, streams desynced)

The tool is the Host header's: from --tool, or the deployment's hosts; otherwise the host itself. The
client is the process's container, or its name, so attribution is the observer's, not a guess.
"""
import argparse
import base64
import json
import os
import signal
import sys
from urllib.parse import unquote_plus

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
from record import Pseudonymiser, load_key, make_record  # noqa: E402

TESTCO = os.path.dirname(os.path.dirname(HERE))


def body_bytes(b):
    if b is None:
        return b""
    if isinstance(b, str):
        return b.encode()
    if isinstance(b, dict) and "base64" in b:
        return base64.b64decode(b["base64"])
    return b""  # not decoded (an encoding the observer doesn't inflate): nothing to keep


def pseudo_path(pseudo, path):
    """A path with any personal data in it pseudonymised, its extensions kept (.csv.part stays): the
    kind of file is what tells an export from a report, and names no one."""
    head, base = os.path.split(path)
    exts = ""
    for _ in range(2):
        stem, ext = os.path.splitext(base)
        if not ext or len(ext) > 6 or not ext[1:].isalnum():
            break
        exts, base = ext + exts, stem
    return os.path.join(pseudo.text(head), pseudo.text(base) + exts) if head else pseudo.text(base) + exts


def main():
    # Ctrl-C in the terminal reaches the whole pipe: ignore it here, so the observer's last lines
    # (its counts) still arrive, and this ends when the observer does.
    signal.signal(signal.SIGINT, signal.SIG_IGN)
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--tool", action="append", default=[], metavar="HOST=TOOL")
    ap.add_argument("--deployment")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    tools = {}
    if a.deployment:
        for name, s in json.load(open(a.deployment)).get("systems", {}).items():
            for h in s.get("hosts", []):
                tools[h.split(":")[0]] = name
    for t in a.tool:
        h, _, name = t.partition("=")
        tools[h] = name
    pseudo = Pseudonymiser(load_key(os.path.join(TESTCO, "keys", "pseudonym.key")))
    files, counts = {}, {"http": 0, "sql": 0, "process": 0, "file": 0}

    def out(name):
        if name not in files:
            files[name] = open(os.path.join(a.out, name), "a", encoding="utf-8", buffering=1)  # a line at a time
        return files[name]

    for line in sys.stdin:
        try:
            e = json.loads(line)
        except json.JSONDecodeError:
            continue
        kind = e.get("kind")
        proc = e.get("process", {})
        client = proc.get("container") or proc.get("name") or "unknown"
        if kind == "http":
            req, resp = e["request"], e["response"]
            host = (req["headers"].get("host") or "").split(":")[0]
            tool = tools.get(host, host or "unknown")
            # The observer passes the query on as sent (percent-encoded); decoded here, as the proxy
            # records it, before pseudonymising: an encoded email (a%40b.com) isn't recognised as one.
            query = {unquote_plus(k): unquote_plus(v) if isinstance(v, str) else v for k, v in (e.get("query") or {}).items()}
            rec = make_record(tool, e["started"], e.get("duration_ms", 0.0), e["method"], e["path"], query,
                              req["headers"], body_bytes(req.get("body")), req["headers"].get("content-type"), resp["status"],
                              resp["headers"], body_bytes(resp.get("body")), resp["headers"].get("content-type"), pseudo)
            rec["client"] = client
            rec["process"] = {k: proc[k] for k in ("pid", "name", "exe", "program", "container") if k in proc}
            rec["via"] = "eBPF: " + ("TLS library, before encryption" if e.get("via") == "tls" else "socket calls")
            if req["headers"].get("x-optum-harness"):
                rec["harness"] = req["headers"]["x-optum-harness"]
            out(f"{tool}.jsonl").write(json.dumps(rec, ensure_ascii=False) + "\n")
            counts["http"] += 1
        elif kind == "sql":
            out("sql.jsonl").write(json.dumps({"started": e["started"], "client": client, "process": proc, "message": e.get("message"),
                                               "query": pseudo.text(e.get("query", ""))}, ensure_ascii=False) + "\n")
            counts["sql"] += 1
        elif kind == "file":
            # Paths only (never contents); a path can name a person (an export named after a customer).
            f = {"at": e["at"], "client": client, "process": proc, "op": e["op"], "path": pseudo_path(pseudo, e["path"])}
            if "to" in e:
                f["to"] = pseudo_path(pseudo, e["to"])
            out("files.jsonl").write(json.dumps(f, ensure_ascii=False) + "\n")
            counts["file"] += 1
        elif kind in ("connect", "exec"):
            out("processes.jsonl").write(json.dumps({**e, "client": client}, ensure_ascii=False) + "\n")
            counts["process"] += 1
        elif kind == "stats":
            json.dump({**e, "written": counts}, open(os.path.join(a.out, "stats.json"), "w"), indent=1)
    for f in files.values():
        f.close()
    print(json.dumps(counts), file=sys.stderr)


if __name__ == "__main__":
    main()
