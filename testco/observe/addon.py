"""mitmproxy addon: record every exchange with a tool as a recording line (record.py).

The proxy runs in reverse mode, one port per tool (compose.yaml); the tool is the upstream's host
name (payments, accounting, automation...). Lines go to $RECORDINGS_DIR/<tool>.jsonl.

Egress mode (the observe-egress service): a forward proxy for real SaaS on the internet. With
$EGRESS_TOOLS set ("api.stripe.com=stripe"), only the hosts listed are recorded, under their tool's
name; the proxy's allow_hosts option passes every other host through untouched, never decrypted.

Personal data is pseudonymised with the key in $PSEUDONYM_KEY_FILE (held by the company, never
next to the recordings); without one, personal values are withheld.
"""
import datetime
import json
import os
import socket
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
# mitmproxy reloads this script when it changes, but Python keeps the record module it imported
# first: a new name in record.py then fails to import and recording stops. Reload it with the script.
import importlib  # noqa: E402
import record  # noqa: E402
importlib.reload(record)
from record import Pseudonymiser, client_label, egress_tool, load_key, make_record  # noqa: E402
from recording_lock import append_line  # noqa: E402

DIR = os.environ.get("RECORDINGS_DIR", "/recordings")
PSEUDO = Pseudonymiser(load_key(os.environ.get("PSEUDONYM_KEY_FILE", "/keys/pseudonym.key")))
EGRESS = os.environ.get("EGRESS_TOOLS")  # set only on the egress instance


class Recorder:
    def __init__(self):
        os.makedirs(DIR, exist_ok=True)
        self.names = {}

    def client(self, flow):
        """Who called: the calling container's service name (testco-automation-1... -> automation), from
        its address; any other machine as a keyed token (record.client_label), never its name."""
        ip = flow.client_conn.peername[0] if flow.client_conn.peername else ""
        if ip not in self.names:
            try:
                name = socket.gethostbyaddr(ip)[0].split(".")[0]
            except (OSError, IndexError):
                name = ip
            self.names[ip] = client_label(name, PSEUDO)
        return self.names[ip]

    @staticmethod
    def _write(tool, line):
        # Opened per write, not kept open: a recording deleted or moved while the proxy runs is
        # simply started again (a kept-open file would go on writing into the deleted one).
        append_line(os.path.join(DIR, f"{tool}.jsonl"), line)  # under the lock retention also takes

    def response(self, flow):
        req, resp = flow.request, flow.response
        if resp is None:
            return
        tool = egress_tool(req.pretty_host, EGRESS) if EGRESS else req.host  # reverse mode: the compose service name
        if tool is None:
            return  # egress: a host not in scope is never recorded
        start = flow.request.timestamp_start
        end = resp.timestamp_end or resp.timestamp_start or start
        started = datetime.datetime.fromtimestamp(start, datetime.timezone.utc).isoformat(timespec="milliseconds")
        rec = make_record(
            tool, started.replace("+00:00", "Z"), (end - start) * 1000.0, req.method, req.path.split("?")[0],
            dict(req.query.items(multi=False)) if req.query else {}, dict(req.headers.items(multi=False)),
            req.get_content(strict=False), req.headers.get("content-type"), resp.status_code,
            dict(resp.headers.items(multi=False)), resp.get_content(strict=False), resp.headers.get("content-type"),
            PSEUDO)
        rec["client"] = self.client(flow)
        harness = req.headers.get("x-optum-harness")
        if harness:  # our own loading and checking tools, not the company's traffic
            rec["harness"] = harness
        self._write(tool, json.dumps(rec, ensure_ascii=False))


addons = [Recorder()]
