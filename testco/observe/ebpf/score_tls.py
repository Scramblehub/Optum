#!/usr/bin/env python3
"""Score the eBPF TLS capture against the proxy's recording of the same calls, then turn the capture
into redacted recording lines and delete the raw capture (it holds plaintext: keys, personal data).

    python3 testco/observe/ebpf/score_tls.py testco/secrets/tls-capture.txt [--tool stripe] [--keep-raw]

The capture: lines "<nsecs> <pid> <tid> <W|R> <bytes> <first bytes, escaped>" from tls_capture.bt.
Each request starts with a write that begins "<METHOD> <path> HTTP/1.1"; its answer is the next read
on that thread that begins "HTTP/1.1 <status>". The proxy's recording (testco/recordings/<tool>.jsonl)
over the capture's span is the answer key.

Scored:
  calls      requests seen by eBPF against the proxy's, in order (method and path, query left out)
  statuses   the same status for each matched call
  process    every request attributed to one named process (pid), with no other process copied out
The redacted lines (testco/data/ebpf/<run>/<tool>.jsonl) use the recorder's own rules: secret headers
redacted, personal data pseudonymised.
"""
import argparse
import datetime
import difflib
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TESTCO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.dirname(HERE))
from record import Pseudonymiser, load_key, make_record  # noqa: E402

LINE = re.compile(r"^(\d+) (\d+) (\d+) ([WR]) (\d+) (.*)$")
REQ = re.compile(rb"^(GET|POST|PUT|PATCH|DELETE|HEAD|OPTIONS) (\S+) HTTP/1\.[01]\r\n")
RESP = re.compile(rb"^HTTP/1\.[01] (\d{3})")


def unescape(s):
    """bpftrace's %r: printable bytes as they are, the rest as \\xNN."""
    out, i = bytearray(), 0
    while i < len(s):
        if s[i] == "\\" and s[i + 1:i + 2] == "x" and i + 3 < len(s) + 1:
            out.append(int(s[i + 2:i + 4], 16))
            i += 4
        else:
            out += s[i].encode("latin-1", "replace")
            i += 1
    return bytes(out)


def parse(path):
    events = []
    for line in open(path, errors="replace"):
        m = LINE.match(line.rstrip("\n"))
        if m:
            events.append({"ns": int(m.group(1)), "pid": int(m.group(2)), "tid": int(m.group(3)), "dir": m.group(4),
                           "bytes": int(m.group(5)), "data": unescape(m.group(6))})
    return events


def calls(events):
    """Requests with their answers, per thread, in order."""
    out, open_req = [], {}
    for e in events:
        if e["dir"] == "W":
            m = REQ.match(e["data"])
            if m:
                head = e["data"].split(b"\r\n\r\n", 1)
                c = {"ns": e["ns"], "pid": e["pid"], "method": m.group(1).decode(), "path": m.group(2).decode().split("?")[0],
                     "query": m.group(2).decode().partition("?")[2], "headers": head[0], "body": head[1] if len(head) > 1 else b"",
                     "status": None}
                out.append(c)
                open_req[e["tid"]] = c
            elif e["tid"] in open_req and not open_req[e["tid"]]["body"]:
                open_req[e["tid"]]["body"] = e["data"]  # the body, written after the headers
        else:
            m = RESP.match(e["data"])
            if m and e["tid"] in open_req and open_req[e["tid"]]["status"] is None:
                open_req[e["tid"]]["status"] = int(m.group(1))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture")
    ap.add_argument("--tool", default="stripe")
    ap.add_argument("--keep-raw", action="store_true")
    a = ap.parse_args()
    events = parse(a.capture)
    got = calls(events)
    if not got:
        sys.exit("no requests in the capture: was the probe attached while the scenario ran?")
    # The proxy's recording over the same span: the capture's monotonic clock has no wall time, so
    # the span is the recording lines written while the capture file was open.
    t_end = datetime.datetime.fromtimestamp(os.path.getmtime(a.capture), datetime.timezone.utc)
    t_start = datetime.datetime.fromtimestamp(os.stat(a.capture).st_mtime - (got[-1]["ns"] - got[0]["ns"]) / 1e9 - 30, datetime.timezone.utc)
    proxy = []
    for line in open(os.path.join(TESTCO, "recordings", f"{a.tool}.jsonl")):
        r = json.loads(line)
        at = datetime.datetime.fromisoformat(r["started"].replace("Z", "+00:00"))
        if t_start <= at <= t_end:
            proxy.append(r)
    want = [f"{r['method']} {r['path']}" for r in proxy]
    have = [f"{c['method']} {c['path']}" for c in got]
    sm = difflib.SequenceMatcher(a=want, b=have, autojunk=False)
    matched = sum(b.size for b in sm.get_matching_blocks())
    status_same = 0
    for blk in sm.get_matching_blocks():
        for k in range(blk.size):
            if proxy[blk.a + k]["response"]["status"] == got[blk.b + k]["status"]:
                status_same += 1
    pids = sorted({c["pid"] for c in got} | {e["pid"] for e in events})
    # Redacted recording lines from the capture, by the recorder's own rules.
    pseudo = Pseudonymiser(load_key(os.path.join(TESTCO, "keys", "pseudonym.key")))
    run = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out_dir = os.path.join(TESTCO, "data", "ebpf", run)
    os.makedirs(out_dir)
    with open(os.path.join(out_dir, f"{a.tool}.jsonl"), "w") as f:
        for c in got:
            headers = {}
            for h in c["headers"].split(b"\r\n")[1:]:
                k, _, v = h.decode("latin-1").partition(":")
                headers[k.strip().lower()] = v.strip()
            q = dict(p.partition("=")[::2] for p in c["query"].split("&") if p)
            rec = make_record(a.tool, t_start.isoformat(timespec="milliseconds").replace("+00:00", "Z"), 0.0, c["method"], c["path"], q,
                              headers, c["body"], headers.get("content-type"), c["status"] or 0, {}, b"", None, pseudo)
            rec["process"] = {"pid": c["pid"], "name": "optumscenario", "via": "eBPF: OpenSSL inside the process, before encryption"}
            f.write(json.dumps(rec) + "\n")
    secret_left = any("authorization" in ln.lower() and "redacted" not in ln.lower() for ln in open(os.path.join(out_dir, f"{a.tool}.jsonl")))
    score = {"run": run, "proxy_calls": len(want), "ebpf_calls": len(have), "matched_in_order": matched,
             "recall": round(matched / len(want), 3) if want else None, "precision": round(matched / len(have), 3) if have else None,
             "status_same": status_same, "processes_copied_out": pids,
             "note": f"bpftrace copies at most BPFTRACE_MAX_STRLEN bytes per buffer: request lines, headers and statuses are whole; bodies are cut",
             "redacted_lines": os.path.join(out_dir, f"{a.tool}.jsonl"), "authorization_left_in_clear": secret_left}
    json.dump(score, open(os.path.join(out_dir, "score.json"), "w"), indent=1)
    if not a.keep_raw:
        os.remove(a.capture)  # plaintext: keys and personal data. Only the redacted lines are kept.
    print(json.dumps(score, indent=1))


if __name__ == "__main__":
    main()
