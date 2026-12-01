"""python3 -m unittest Core/observe/made_by/test_made_by_n8n.py: the n8n layer on a hand-written event log."""
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import made_by_n8n  # noqa: E402


def event(name, ts, wf, node, ex):
    return json.dumps({"eventName": name, "ts": ts,
                       "payload": {"workflowId": wf, "executionId": ex, "nodeName": node}}) + "\n"


class N8nLayer(unittest.TestCase):
    def setUp(self):
        lines = [
            event("n8n.node.started", "2026-11-30T19:50:47.000-05:00", "orders", "Get paid orders", "1"),
            event("n8n.node.finished", "2026-11-30T19:50:47.100-05:00", "orders", "Get paid orders", "1"),
            event("n8n.node.started", "2026-11-30T19:50:47.100-05:00", "orders", "Find invoice", "1"),
            # A second flow overlapping the first one's step.
            event("n8n.node.started", "2026-11-30T19:50:47.120-05:00", "carts", "Send reminder", "2"),
            event("n8n.node.finished", "2026-11-30T19:50:47.180-05:00", "carts", "Send reminder", "2"),
            event("n8n.node.finished", "2026-11-30T19:50:47.200-05:00", "orders", "Find invoice", "1"),
            '{"eventName":"n8n.audit.user.login.success","payload":{"userEmail":"someone@example.com"}}\n',
        ]
        f = tempfile.NamedTemporaryFile("w", suffix=".log", delete=False)
        f.writelines(lines)
        f.close()
        self.path = f.name
        base = 1_000_000_000  # the probe's clock at 19:50:47.000
        wall = int(__import__("datetime").datetime.fromisoformat("2026-11-30T19:50:47.000-05:00").timestamp()) * 10**9
        self.at = lambda ms: base + ms * 1_000_000
        graph = [("n8n:orders/Get paid orders", "http:shop/orders", "reads"),
                 ("n8n:orders/Find invoice", "http:acct/jsonrpc", "sends_to"),
                 ("n8n:carts/Send reminder", "http:mkt/send", "sends_to")]
        self.layer = made_by_n8n.Layer({"7": self.path}, wall - base, graph)

    def tearDown(self):
        os.unlink(self.path)

    def test_the_running_step_with_its_static_kind(self):
        self.assertEqual(self.layer.maker("7", self.at(50), "http:shop/orders"), ("n8n:orders/Get paid orders", "reads"))

    def test_overlap_resolved_by_the_static_graph(self):
        self.assertEqual(self.layer.maker("7", self.at(150), "http:mkt/send"), ("n8n:carts/Send reminder", "sends_to"))
        self.assertEqual(self.layer.maker("7", self.at(150), "http:acct/jsonrpc"), ("n8n:orders/Find invoice", "sends_to"))

    def test_outside_every_step(self):
        self.assertEqual(self.layer.maker("7", self.at(900), "http:shop/orders"), (None, None))
        self.assertEqual(self.layer.stats["n8n_no_step"], 1)

    def test_other_processes_are_not_n8n(self):
        self.assertFalse(self.layer.owns("8"))


if __name__ == "__main__":
    unittest.main()
