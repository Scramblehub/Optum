"""The n8n tool layer for made-by: which flow step sent a request the n8n process wrote.

Every HTTP Request step in n8n runs the same JavaScript (the node type's execute()), and axios writes
the request after an await, so the stack names neither the flow nor the step. n8n's own event log does:
it records `n8n.node.started` and `n8n.node.finished` for each step of each execution, with the
workflow's id, the step's name and the time (milliseconds). A request written by the n8n process is
credited to the step running at that moment, named as the n8n adapter names it in the static graph:
`n8n:<workflow id>/<step name>` (Core/adapters/n8n/optum_n8n.py).

Only those two events are read (the capture keeps only their lines: the log also holds audit events,
such as a user's login and email). No business data is in them.

Where two executions overlap (two flows at once), the step whose static edge reaches the request's
endpoint wins; still several, or none, and the request is left unattributed.
"""
import collections
import datetime
import json


def steps(path):
    """[(start_ns, end_ns, "n8n:<workflow>/<step>")] from n8n's event log (wall-clock nanoseconds)."""
    started, out = {}, []
    for line in open(path, encoding="utf-8", errors="replace"):
        if '"n8n.node.' not in line:
            continue
        try:
            e = json.loads(line)
        except ValueError:
            continue
        p, name = e.get("payload", {}), e.get("eventName")
        if name not in ("n8n.node.started", "n8n.node.finished"):
            continue
        t = int(datetime.datetime.fromisoformat(e["ts"]).timestamp() * 1000) * 1_000_000
        key = (p.get("executionId"), p.get("workflowId"), p.get("nodeName"))
        if name == "n8n.node.started":
            started[key] = t
        elif key in started:
            # The log's times are whole milliseconds: widen the window by one at each end.
            out.append((started.pop(key) - 1_000_000, t + 1_000_000, f"n8n:{key[1]}/{key[2]}"))
    return sorted(out)


class Layer:
    """Credits requests from the given n8n processes (host pid -> its event log)."""

    def __init__(self, logs, clock_offset_ns, graph_edges):
        self.windows = {pid: steps(path) for pid, path in logs.items()}
        self.offset = clock_offset_ns  # wall clock minus the probe's (monotonic) clock
        self.reaches = collections.defaultdict(dict)  # step -> target -> static edge kind
        for f, t, k in graph_edges:
            if f.startswith("n8n:"):
                self.reaches[f][t] = k
        self.stats = collections.Counter()

    def owns(self, pid):
        return pid in self.windows

    def maker(self, pid, ns, target):
        """(step id, edge kind) for a request written at probe time ns, or (None, None)."""
        t = ns + self.offset
        running = [s for a, b, s in self.windows.get(pid, []) if a <= t <= b]
        if len(running) > 1:
            running = [s for s in running if target in self.reaches.get(s, {})] or running
        if len(set(running)) != 1:
            self.stats["n8n_no_step" if not running else "n8n_ambiguous"] += 1
            return None, None
        step = running[0]
        self.stats["n8n_by_the_running_step"] += 1
        return step, self.reaches.get(step, {}).get(target, "sends_to")
