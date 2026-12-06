#!/usr/bin/env python3
"""optum app: Optum Audit in the browser, served from this computer only. Started on test history and
apps, and driven as its page drives it:
- refused: a request whose Host isn't the app's own (another site reaching it through DNS), an API
  call without the token or with a wrong one;
- the page and its script are served, with a strict content security policy;
- scan finds the tools; include, skip and personal are kept, and survive a restart; a tool added by
  name (in the catalog or not) is included;
- the person's own AI (optum-audit mcp): it sees the tools as counts (no address), its suggestions need
  a known tool and a reason, are shown in the app and applied only when the person accepts, and say so;
  every call it makes is logged in the data folder;
- the Assistant's keys: kept apart from the settings, readable by the person only, never sent back to the page,
  sent only to their service, never over plain http:// to another computer, and never echoed in an error;
  https:// with a certificate the system doesn't trust: refused before anything is sent;
- the Assistant: the person's own AI, two ways (a stand-in Claude Code; a stand-in OpenAI-compatible server):
  each turns into the same events; Claude Code gets only Optum's MCP server and resumes its session; for
  the other, Optum runs the tool loop with only the tools the person allows, logs each call, and hides
  the model's <think> reasoning; a failing AI is an error, not a hang; http:// addresses only;
- new versions: the person is asked once; only after a yes does the page get the site's address to read;
- a statement's name can't leave the statements folder; a file that isn't a CSV is refused;
- the report includes only what was included: the skipped and personal tools, and every merchant on
  the statement that isn't a known tool (groceries, streaming), are in none of the files;
- a file outside the report can't be downloaded;
- forget everything empties the data folder;
- beta usage data (to a stand-in address): never asked twice, nothing queued before yes; the page may
  reach only that address; after yes the events hold counts and the names of included catalog tools
  only (no personal, skipped or typed-in tool, no merchant, amount, path or address), each passing the
  telemetry Worker's own checks; forget sends its event and drops the id; no stops everything.

    check_app.py OPTUM_BINARY"""
import http.client
import json
import os
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, HTTPServer, ThreadingHTTPServer

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
END, DAY = 1796083199, 86400


def chrome_us(t):
    return int((t + 11644473600) * 1e6)


def start(d, data, env=None):
    p = subprocess.Popen([OPTUM, "app", "--no-open", "--data", data, "--history", os.path.join(d, "Default", "History"),
                          "--apps-dir", os.path.join(d, "apps"), "--as-of", "2026-11-30"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                         env=env)
    url = ""
    for _ in range(4):
        line = p.stdout.readline()
        if line.startswith("Open: "):
            url = line[6:].strip()
            break
    host, rest = url[len("http://"):].split("/", 1)
    return p, host, rest.split("#t=")[1]


# A stand-in for the claude CLI: records how it was run, and answers as `claude -p --output-format stream-json` does.
FAKE_CLAUDE = r"""#!/usr/bin/env python3
import json, os, sys
prompt = sys.stdin.read()
open(os.environ["FAKE_CLAUDE_LOG"], "a").write(json.dumps({"argv": sys.argv[1:], "prompt": prompt}) + "\n")
if "FAIL" in prompt:
    sys.stderr.write("not signed in\n"); sys.exit(3)
out = lambda x: print(json.dumps(x), flush=True)
out({"type": "system", "subtype": "init", "session_id": "sess-1", "mcp_servers": [{"name": "optum-audit", "status": "connected"}]})
out({"type": "stream_event", "event": {"type": "content_block_start", "content_block": {"type": "thinking"}}})
out({"type": "assistant", "message": {"content": [{"type": "tool_use", "id": "t1", "name": "mcp__optum-audit__list_tools", "input": {}}]}})
out({"type": "user", "message": {"content": [{"type": "tool_result", "tool_use_id": "t1", "content": [{"type": "text", "text": "3 tools"}]}]}})
for piece in ("You said: ", prompt.strip()):
    out({"type": "stream_event", "event": {"type": "content_block_delta", "delta": {"type": "text_delta", "text": piece}}})
out({"type": "result", "subtype": "success", "is_error": False, "result": "ok", "session_id": "sess-1"})
"""


class FakeOpenAI(BaseHTTPRequestHandler):
    """An OpenAI-compatible server: lists one model; asks for list_tools first, then answers from its result."""
    seen = []
    headers = []

    def log_message(self, *a):
        pass

    def reply(self, body):
        data = json.dumps(body).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        self.reply({"data": [{"id": "small-model"}, {"id": "big-model"}]} if self.path == "/v1/models" else {})

    def do_POST(self):
        req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        FakeOpenAI.seen.append(req)
        FakeOpenAI.headers.append(dict(self.headers))
        if req.get("model") == "slow":
            time.sleep(8)
        if req.get("model") == "echo-key":  # a service that echoes a wrong key back
            data = json.dumps({"error": {"message": "Incorrect API key provided: " + self.headers.get("Authorization", "")}}).encode()
            self.send_response(401)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return
        tool_msgs = [m for m in req["messages"] if m["role"] == "tool"]
        if not tool_msgs and any(t["function"]["name"] == "list_tools" for t in req.get("tools", [])):
            msg = {"role": "assistant", "content": "<think>plan</think>", "tool_calls": [
                {"id": "c1", "type": "function", "function": {"name": "list_tools", "arguments": "{}"}}]}
        else:
            msg = {"role": "assistant", "content": "<think>secret reasoning</think>Done: " + ("saw tools" if tool_msgs and "HubSpot" in tool_msgs[-1]["content"] else "no tools")}
        self.reply({"choices": [{"message": msg, "finish_reason": "stop"}]})


def run_events(c, run):
    events, after = [], 0
    for _ in range(400):
        st, r = c.j("GET", f"/api/assistant/run?id={run}&after={after}")
        if st != 200:
            return events + [{"k": "http", "st": st}]
        events += r["events"]
        after = r["next"]
        if r["done"]:
            return events
        time.sleep(0.05)
    return events + [{"k": "hung"}]


class Client:
    def __init__(self, host, token):
        self.host, self.token = host, token

    def req(self, method, path, body=None, token=True, host=None, raw=False):
        c = http.client.HTTPConnection(*self.host.split(":"), timeout=20)
        headers = {"Host": host or self.host}
        if token:
            headers["X-Optum-Token"] = self.token if token is True else token
        data = None
        if body is not None:
            data = body.encode() if raw else json.dumps(body).encode()
            headers["Content-Type"] = "text/csv" if raw else "application/json"
        c.request(method, path, body=data, headers=headers)
        r = c.getresponse()
        out = r.read().decode("utf-8", "replace")
        c.close()
        return r.status, out, dict(r.getheaders())

    def j(self, method, path, body=None, **k):
        st, out, _ = self.req(method, path, body, **k)
        return st, json.loads(out) if out.startswith("{") else out


with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, "Default"))
    db = sqlite3.connect(os.path.join(d, "Default", "History"))
    db.executescript("CREATE TABLE urls (id INTEGER PRIMARY KEY, url TEXT); CREATE TABLE visits (id INTEGER PRIMARY KEY, url INTEGER, visit_time INTEGER, visit_duration INTEGER);")
    db.executemany("INSERT INTO urls VALUES (?, ?)", [(1, "https://app.hubspot.com/x"), (2, "https://calendly.com/y"), (3, "https://chatgpt.com/c"),
                                                       (4, "https://www.salesforce.com/pricing")])
    db.executemany("INSERT INTO visits (url, visit_time, visit_duration) VALUES (?, ?, ?)",
                   [(u, chrome_us(END - k * DAY - 40000), int(300e6)) for u in (1, 2, 3) for k in (1, 3, 8)] + [(4, chrome_us(END - 2 * DAY), int(30e6))])
    db.commit()
    db.close()
    os.makedirs(os.path.join(d, "apps"))
    open(os.path.join(d, "apps", "slack.desktop"), "w").write("[Desktop Entry]\nName=Slack\n")
    data = os.path.join(d, "data")
    open(os.path.join(d, "claude"), "w").write(FAKE_CLAUDE)
    os.chmod(os.path.join(d, "claude"), 0o755)
    os.environ.update(OPTUM_CLAUDE=os.path.join(d, "claude"), FAKE_CLAUDE_LOG=os.path.join(d, "claude-calls.jsonl"))
    fake = ThreadingHTTPServer(("127.0.0.1", 0), FakeOpenAI)
    threading.Thread(target=fake.serve_forever, daemon=True).start()
    fake_url = f"http://127.0.0.1:{fake.server_port}/v1"

    p, host, token = start(d, data)
    try:
        c = Client(host, token)
        st, page, hdr = c.req("GET", "/", token=False)
        check(st == 200 and 'data-view="audit"' in page and 'data-go="dashboard"' in page and "default-src 'none'" in hdr.get("Content-Security-Policy", ""), f"the page, with a strict CSP: {st}")
        check(c.req("GET", "/app.js", token=False)[0] == 200, "its script")
        check(-1 < page.find('id="update"') < page.find('class="view') and -1 < page.find('id="updates-ask"') < page.find('class="view'),
              "the new-version banner and question sit above every view, so they're seen wherever Optum opens")
        check("[hidden] { display: none !important; }" in c.req("GET", "/app.css", token=False)[1], "hidden panels stay hidden, whatever their display")
        check(c.req("GET", "/", token=False, host="evil.example:80")[0] == 403, "another Host (DNS rebinding) refused")
        check(c.req("GET", "/api/state", token=False)[0] == 403 and c.req("GET", "/api/state", token="0" * 64)[0] == 403, "no token, or a wrong one: refused")

        # New versions: asked once; only after a yes is the page given where to look (the site's public file).
        st, s = c.j("GET", "/api/state")
        check(s.get("version") and s.get("updates_possible") is True and s.get("updates") is None and s.get("update_url") is None,
              f"not asked yet, nothing to fetch: {[s.get(k) for k in ('version', 'updates_possible', 'updates', 'update_url')]}")
        check("https://optumssc.com" in hdr.get("Content-Security-Policy", ""), "the page may read the site's version file")
        check(c.j("POST", "/api/updates", {"check": "yes"})[0] == 400, "check: true or false only")
        st, s = c.j("POST", "/api/updates", {"check": True})
        check(st == 200 and s.get("updates") is True and s.get("update_url") == "https://optumssc.com/downloads/latest.json", f"yes: where to look: {s.get('update_url')}")
        st, s = c.j("POST", "/api/updates", {"check": False})
        check(s.get("updates") is False and s.get("update_url") is None, "no: nothing to fetch")

        st, s = c.j("POST", "/api/scan", {"browsers": True, "apps": True})
        names = {t["vendor"]: t for t in s.get("tools", [])} if st == 200 else {}
        check(st == 200 and {"HubSpot", "Calendly", "OpenAI", "Slack", "Salesforce"} <= set(names), f"scan: the tools found: {sorted(names)}")
        check(names.get("Salesforce", {}).get("website_only") is True, "Salesforce: only its website")
        for v, dcs in (("HubSpot", "include"), ("Calendly", "include"), ("OpenAI", "personal"), ("Salesforce", "exclude"), ("Slack", "include")):
            c.j("POST", "/api/decide", {"vendor": v, "decision": dcs})
        check(c.j("POST", "/api/decide", {"vendor": "HubSpot", "decision": "maybe"})[0] == 400, "a decision that isn't include, exclude or personal: refused")
        st, s = c.j("POST", "/api/add", {"name": "quickbooks"})
        st2, s = c.j("POST", "/api/add", {"name": "Family Ledger Pro"})
        added = {t["vendor"]: t for t in s.get("tools", []) if t["added"]}
        check(st == 200 and st2 == 200 and added.get("QuickBooks", {}).get("decision") == "include" and "Family Ledger Pro" in added,
              f"added by name, the catalog's spelling, included: {sorted(added)}")
        check(c.j("POST", "/api/add", {"name": "x" * 200})[0] == 400, "a name too long: refused")

        # The person's own AI (optum-audit mcp, on the same data while the app runs): it sees counts, suggests
        # with a reason, and never decides; the person accepts in the app, and the decision says so.
        rpc = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18"}},
               {"jsonrpc": "2.0", "method": "notifications/initialized"},
               {"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": "list_tools", "arguments": {}}},
               {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "propose_decision", "arguments":
                   {"vendor": "Salesforce", "decision": "include", "reason": "Your sales team signs in to it."}}},
               {"jsonrpc": "2.0", "id": 4, "method": "tools/call", "params": {"name": "propose_decision", "arguments":
                   {"vendor": "Not A Tool", "decision": "include", "reason": "x"}}},
               {"jsonrpc": "2.0", "id": 5, "method": "tools/call", "params": {"name": "propose_decision", "arguments":
                   {"vendor": "HubSpot", "decision": "include"}}}]
        m = subprocess.run([os.path.join(os.path.dirname(OPTUM), "optum-audit"), "mcp", "--data", data],
                           input="".join(json.dumps(x) + "\n" for x in rpc), capture_output=True, text=True, timeout=60)
        replies = {r["id"]: r for r in map(json.loads, m.stdout.splitlines())}
        listed = replies.get(2, {}).get("result", {}).get("content", [{}])[0].get("text", "")
        check(set(replies) == {1, 2, 3, 4, 5} and "HubSpot" in listed and "app.hubspot.com/x" not in listed and "chatgpt.com/c" not in listed,
              f"mcp: answered, the tools listed as counts, no address: {sorted(replies)} {listed[:200]}")
        check(not replies.get(3, {}).get("result", {}).get("isError") and replies.get(4, {}).get("result", {}).get("isError")
              and replies.get(5, {}).get("result", {}).get("isError"), "mcp: a suggestion taken; an unknown tool, or no reason, refused")
        st, s = c.j("GET", "/api/state")
        sf = next((t for t in s.get("tools", []) if t["vendor"] == "Salesforce"), {})
        check(sf.get("decision") == "exclude" and sf.get("proposal", {}).get("decision") == "include" and "sales team" in sf["proposal"].get("reason", ""),
              f"the suggestion is shown, not applied: {sf}")
        st, s = c.j("POST", "/api/decide", {"vendor": "Salesforce", "decision": "include", "by": "ai"})
        sf = next((t for t in s.get("tools", []) if t["vendor"] == "Salesforce"), {})
        check(sf.get("decision") == "include" and "accepting your AI" in sf.get("decided_by", ""), f"accepted by the person, and recorded so: {sf}")
        st, s = c.j("POST", "/api/decide", {"vendor": "Salesforce", "decision": "exclude"})
        sf = next((t for t in s.get("tools", []) if t["vendor"] == "Salesforce"), {})
        check("decided_by" not in sf, f"changed by hand after: the person's own decision: {sf}")
        log = open(os.path.join(data, "ai-log.jsonl")).read().splitlines()
        check(len(log) == 4 and all("tool" in json.loads(x) for x in log), f"every call the AI made, logged with the data: {len(log)}")

        # AI connections: three servers, apart; only Solo's own can be switched, a tool at a time, and the running
        # server obeys at once. Its activity is the same log, newest first.
        st, aiv = c.j("GET", "/api/ai")
        srv = {x["id"]: x for x in aiv.get("servers", [])} if st == 200 else {}
        check(set(srv) == {"audit", "setup", "polish"} and srv["audit"]["available"] and not srv["setup"]["available"] and not srv["polish"]["available"]
              and srv["audit"]["on"] and " mcp" in srv["audit"]["claude_code"] and "optum-audit" in srv["audit"]["config"],
              f"the three connections: {sorted(srv)}")
        check(len(aiv.get("activity", [])) == 4 and aiv["activity"][0]["server"] == "audit", "the activity: the AI's calls, newest first")
        check(c.j("POST", "/api/ai", {"server": "setup", "allow": True})[0] == 400, "the Workshop's connections aren't switched here")
        check(c.j("POST", "/api/ai", {"server": "audit", "tool": "delete_everything", "allow": True})[0] == 400, "an unknown tool: refused")
        st, aiv = c.j("POST", "/api/ai", {"server": "audit", "tool": "propose_decision", "allow": False})
        tools_now = {t["name"]: t["allowed"] for t in aiv["servers"][0]["tools"]}
        check(st == 200 and tools_now == {"list_tools": True, "propose_decision": False}, f"one tool switched off: {tools_now}")
        rpc2 = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}},
                {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
                {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "propose_decision", "arguments":
                    {"vendor": "Slack", "decision": "exclude", "reason": "x"}}}]
        m = subprocess.run([os.path.join(os.path.dirname(OPTUM), "optum-audit"), "mcp", "--data", data],
                           input="".join(json.dumps(x) + "\n" for x in rpc2), capture_output=True, text=True, timeout=60)
        replies = {r["id"]: r for r in map(json.loads, m.stdout.splitlines())}
        listed = [t["name"] for t in replies.get(2, {}).get("result", {}).get("tools", [])]
        check(listed == ["list_tools"] and replies.get(3, {}).get("result", {}).get("isError"), f"the server lists only what's allowed, and refuses the rest: {listed}")
        last = json.loads(open(os.path.join(data, "ai-log.jsonl")).read().splitlines()[-1])
        check(last.get("refused") is True and last.get("tool") == "propose_decision", f"a refused call is logged as refused: {last}")
        st, s = c.j("GET", "/api/state")
        check("proposal" not in next(t for t in s["tools"] if t["vendor"] == "Slack"), "and no suggestion was recorded")
        st, aiv = c.j("POST", "/api/ai", {"server": "audit", "allow": True})
        check(all(t["allowed"] for t in aiv["servers"][0]["tools"]), "the whole connection switched back on")

        # The Assistant, with Claude Code (a stand-in): only Optum's MCP server, no built-in tools; its stream
        # becomes the page's events; the next turn resumes the same session.
        st, info = c.j("GET", "/api/assistant")
        prov = {x["id"]: x for x in info.get("providers", [])} if st == 200 else {}
        check(prov.get("claude-code", {}).get("ready") is True and prov.get("openai", {}).get("ready") is False, f"the providers: {info}")
        st, r = c.j("POST", "/api/assistant/send", {"provider": "claude-code", "conversation": "", "message": "hello there"})
        ev = run_events(c, r.get("run", "")) if st == 200 else []
        kinds = [e["k"] for e in ev]
        conv = ev[0].get("conversation", "") if ev else ""
        check(kinds == ["start", "thinking", "tool", "tool_result", "text", "text", "done"] and conv, f"Claude Code's events: {kinds}")
        check(next((e for e in ev if e["k"] == "tool"), {}).get("name") == "list_tools", "its tool's name, without the server's prefix")
        check("".join(e["t"] for e in ev if e["k"] == "text") == "You said: hello there", "its reply")
        calls = [json.loads(x) for x in open(os.path.join(d, "claude-calls.jsonl")).read().splitlines()]
        a0 = calls[0]["argv"] if calls else []
        flag = lambda args, f: args[args.index(f) + 1] if f in args else None  # noqa: E731
        check(flag(a0, "--tools") == "" and "--strict-mcp-config" in a0 and "--resume" not in a0, f"no built-in tools, only the MCP config given: {a0}")
        mcfg = json.load(open(flag(a0, "--mcp-config") or os.devnull)) if flag(a0, "--mcp-config") else {}
        srv_cfg = mcfg.get("mcpServers", {}).get("optum-audit", {})
        check(list(mcfg.get("mcpServers", {})) == ["optum-audit"] and "mcp" in srv_cfg.get("args", []) and data in srv_cfg.get("args", []),
              f"one server, Optum's, on this data folder: {mcfg}")
        st, r = c.j("POST", "/api/assistant/send", {"provider": "claude-code", "conversation": conv, "message": "again"})
        ev = run_events(c, r.get("run", "")) if st == 200 else []
        calls = [json.loads(x) for x in open(os.path.join(d, "claude-calls.jsonl")).read().splitlines()]
        check(ev and ev[-1]["k"] == "done" and len(calls) == 2 and flag(calls[1]["argv"], "--resume") == "sess-1", "the next turn resumes the session")
        st, r = c.j("POST", "/api/assistant/send", {"provider": "claude-code", "conversation": conv, "message": "FAIL please"})
        ev = run_events(c, r.get("run", "")) if st == 200 else []
        check([e["k"] for e in ev][-1:] == ["error"] and "not signed in" in ev[-1].get("t", ""), f"a failing CLI: an error, with what it said: {ev[-1:]}")
        st, r = c.j("POST", "/api/assistant/send", {"provider": "claude-code", "conversation": conv, "message": "after a failure"})
        check(st == 200 and run_events(c, r.get("run", ""))[-1]["k"] == "done", "and the conversation goes on")
        # Saved after each reply: listed, and shown again as the page drew it (the text's pieces joined).
        claude_conv = conv
        st, info = c.j("GET", "/api/assistant")
        listed = {x["id"]: x for x in info.get("conversations", [])}
        cl = listed.get(claude_conv, {})
        check(cl.get("title") == "hello there" and cl.get("turns") == 4 and cl.get("provider") == "claude-code", f"the conversation, listed: {cl}")
        st, saved = c.j("GET", f"/api/assistant/conversation?id={claude_conv}")
        turns = saved.get("turns", []) if st == 200 else []
        check([t.get("you") for t in turns] == ["hello there", "again", "FAIL please", "after a failure"], f"its messages: {turns}")
        check(turns and [e["k"] for e in turns[0]["events"]] == ["thinking", "tool", "tool_result", "text", "done"]
              and turns[0]["events"][3].get("t") == "You said: hello there" and turns[2]["events"][-1]["k"] == "error", f"its replies, as drawn: {turns[:1]}")
        check(os.path.exists(os.path.join(data, "conversations", claude_conv + ".json")), "kept in the data folder")
        check(c.j("GET", "/api/assistant/conversation?id=../state")[0] == 404 and c.j("GET", "/api/assistant/conversation?id=0123456789abcdef")[0] == 404
              and c.j("POST", "/api/assistant/conversation/delete", {"id": "../state"})[0] == 400 and os.path.exists(os.path.join(data, "state.json")),
              "an id that isn't one names no file")
        st, r = c.j("POST", "/api/assistant/send", {"provider": "openai", "conversation": claude_conv, "message": "switch"})
        check(st == 400 and "keeps its AI" in r.get("error", ""), f"a conversation keeps its AI: {r}")

        # The Assistant with an OpenAI-compatible server (a stand-in): only http:// addresses; its models listed;
        # Optum runs the tool loop with the tools allowed now, logs each call, and drops <think> reasoning.
        check(c.j("POST", "/api/assistant/settings", {"openai": {"base_url": "file:///etc/passwd", "model": "x"}})[0] == 400, "not http://: refused")
        st, m = c.j("POST", "/api/assistant/models", {"base_url": fake_url})
        check(st == 200 and m.get("models") == ["small-model", "big-model"], f"the server's models: {m}")
        st, info = c.j("POST", "/api/assistant/settings", {"provider": "openai", "openai": {"base_url": fake_url, "model": "small-model"}})
        prov = {x["id"]: x for x in info.get("providers", [])} if st == 200 else {}
        check(info.get("provider") == "openai" and prov.get("openai", {}).get("ready") is True, f"set up: {info}")
        st, r = c.j("POST", "/api/assistant/send", {"provider": "openai", "conversation": "", "message": "what do I use?"})
        ev = run_events(c, r.get("run", "")) if st == 200 else []
        kinds = [e["k"] for e in ev if e["k"] != "thinking"]
        text = "".join(e["t"] for e in ev if e["k"] == "text")
        check(kinds == ["start", "tool", "tool_result", "text", "done"] and text == "Done: saw tools", f"the loop: {kinds} {text!r}")
        check("<think>" not in json.dumps(ev) and "reasoning" not in json.dumps(ev) and "hubspot.com" not in json.dumps(FakeOpenAI.seen), "no <think> reasoning shown; no address sent to the model")
        check(FakeOpenAI.seen and FakeOpenAI.seen[0].get("model") == "small-model", "the model chosen")
        last = json.loads(open(os.path.join(data, "ai-log.jsonl")).read().splitlines()[-1])
        check(last.get("tool") == "list_tools" and "Assistant" in last.get("via", ""), f"its tool call is logged, with how it came: {last}")
        c.j("POST", "/api/ai", {"server": "audit", "tool": "list_tools", "allow": False})
        FakeOpenAI.seen.clear()
        st, r = c.j("POST", "/api/assistant/send", {"provider": "openai", "conversation": "", "message": "and now?"})
        ev = run_events(c, r.get("run", "")) if st == 200 else []
        offered = [t["function"]["name"] for t in FakeOpenAI.seen[0].get("tools", [])] if FakeOpenAI.seen else None
        check(offered == ["propose_decision"] and "".join(e["t"] for e in ev if e["k"] == "text") == "Done: no tools",
              f"a tool switched off isn't offered: {offered}")
        c.j("POST", "/api/ai", {"server": "audit", "allow": True})
        st, info = c.j("POST", "/api/assistant/settings", {"openai": {"base_url": "http://127.0.0.1:9/v1", "model": "x"}})
        st, r = c.j("POST", "/api/assistant/send", {"provider": "openai", "conversation": "", "message": "hi"})
        ev = run_events(c, r.get("run", "")) if st == 200 else []
        check(ev and ev[-1]["k"] == "error", f"a server that isn't there: an error: {ev[-1:]}")

        # Keys: by service, apart from the settings, never sent back; only over https:// or to this computer.
        KEY = "sk-test-0123456789abcdef"
        check(c.j("POST", "/api/assistant/settings", {"openai": {"base_url": "http://example.test/v1", "model": "m", "key": KEY}})[0] == 400,
              "a key over plain http:// to another computer: refused")
        st, info = c.j("POST", "/api/assistant/settings", {"provider": "openai", "openai": {"base_url": fake_url, "model": "small-model", "key": KEY}})
        po = next((x for x in info.get("providers", []) if x["id"] == "openai"), {})
        check(st == 200 and po.get("key") is True and KEY not in json.dumps(info), f"saved, and not sent back: {po.get('key')}")
        check(KEY not in c.req("GET", "/api/state")[1] and KEY not in open(os.path.join(data, "state.json")).read(), "not in the app's state")
        kf = os.path.join(data, "assistant-keys.json")
        check(os.path.exists(kf) and (os.stat(kf).st_mode & 0o077) == 0, "kept in the data folder, readable by the person only")
        FakeOpenAI.headers.clear()
        st, r = c.j("POST", "/api/assistant/send", {"provider": "openai", "conversation": "", "message": "hi"})
        ev = run_events(c, r.get("run", "")) if st == 200 else []
        check(ev and ev[-1]["k"] == "done" and FakeOpenAI.headers and FakeOpenAI.headers[0].get("Authorization") == "Bearer " + KEY,
              "sent to its service as a Bearer key")
        c.j("POST", "/api/assistant/settings", {"openai": {"base_url": fake_url, "model": "echo-key"}})
        st, r = c.j("POST", "/api/assistant/send", {"provider": "openai", "conversation": "", "message": "hi"})
        ev = run_events(c, r.get("run", "")) if st == 200 else []
        check(ev and ev[-1]["k"] == "error" and "refused the key" in ev[-1]["t"] and KEY not in json.dumps(ev), f"a refused key, not echoed: {ev[-1:]}")
        # Stop ends a request in flight at once: the conversation is free again, not after the model answers.
        c.j("POST", "/api/assistant/settings", {"openai": {"base_url": fake_url, "model": "slow"}})
        st, r = c.j("POST", "/api/assistant/send", {"provider": "openai", "conversation": "", "message": "hi"})
        time.sleep(0.5)
        t0 = time.time()
        c.j("POST", "/api/assistant/stop", {"run": r.get("run", "")})
        ev = run_events(c, r.get("run", ""))
        conv = ev[0].get("conversation", "") if ev else ""
        free = False
        while time.time() - t0 < 3 and not free:
            free = c.j("POST", "/api/assistant/send", {"provider": "openai", "conversation": conv, "message": "again"})[0] == 200
            time.sleep(0.1)
        check(ev and ev[-1]["k"] == "stopped" and free, f"stopped, and free again within 3 seconds (the model takes 8): {ev[-1:]} {free}")
        c.j("POST", "/api/assistant/settings", {"openai": {"base_url": fake_url, "model": "small-model"}})
        st, info = c.j("POST", "/api/assistant/settings", {"openai": {"base_url": fake_url, "model": "small-model", "key": ""}})
        check(not os.path.exists(kf) and not next(x for x in info["providers"] if x["id"] == "openai")["key"], "forgotten")
        saved_all = "".join(open(os.path.join(data, "conversations", f)).read() for f in os.listdir(os.path.join(data, "conversations")))
        check(KEY not in saved_all and "secret reasoning" not in saved_all, "no key and no <think> reasoning in the saved conversations")
        st, info = c.j("GET", "/api/assistant")
        stopped = next((x for x in info.get("conversations", []) if x["id"] == conv), {})
        st, saved = c.j("GET", f"/api/assistant/conversation?id={conv}")
        check(stopped.get("turns", 0) >= 1 and saved.get("turns", [{}])[0].get("events", [{}])[-1].get("k") == "stopped", f"a stopped reply is kept as stopped: {saved}")
        # https:// to a server whose certificate the system doesn't trust: nothing is sent.
        tls_dir = os.path.join(d, "tls")
        os.makedirs(tls_dir)
        made = subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1", "-subj", "/CN=127.0.0.1",
                               "-keyout", os.path.join(tls_dir, "k.pem"), "-out", os.path.join(tls_dir, "c.pem")], capture_output=True)
        if made.returncode == 0:
            import ssl
            tls = HTTPServer(("127.0.0.1", 0), FakeOpenAI)
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(os.path.join(tls_dir, "c.pem"), os.path.join(tls_dir, "k.pem"))
            tls.socket = ctx.wrap_socket(tls.socket, server_side=True)
            threading.Thread(target=tls.serve_forever, daemon=True).start()
            tls_url = f"https://127.0.0.1:{tls.server_port}/v1"
            FakeOpenAI.seen.clear()
            st, m = c.j("POST", "/api/assistant/models", {"base_url": tls_url, "key": KEY})
            check(st == 400 and "certificate" in m.get("error", ""), f"an untrusted certificate: refused: {m}")
            c.j("POST", "/api/assistant/settings", {"openai": {"base_url": tls_url, "model": "small-model"}})
            st, r = c.j("POST", "/api/assistant/send", {"provider": "openai", "conversation": "", "message": "hi"})
            ev = run_events(c, r.get("run", "")) if st == 200 else []
            check(ev and ev[-1]["k"] == "error" and "certificate" in ev[-1]["t"] and not FakeOpenAI.seen, f"and nothing sent: {ev[-1:]}")
        else:
            fails.append("openssl wasn't there to make a test certificate")
        check(c.j("GET", "/api/assistant/run?id=nope&after=0")[0] == 404 and c.req("GET", "/api/assistant", token=False)[0] == 403, "no such run; the token needed")

        csv = "Date,Description,Amount,Currency\n" + "".join(
            f"2026-{m}-0{k},{n},{a},GBP\n" for m in ("09", "10", "11") for k, (n, a) in enumerate((("HUBSPOT INC", 45), ("CALENDLY", 12), ("OPENAI *CHATGPT", 20),
                                                                                                   ("TESCO STORES 1234", 42.1), ("NETFLIX.COM", 10.99)), 1))
        st, s = c.j("POST", "/api/statement?name=" + "../../escaped.csv", csv, raw=True)
        check(st == 200 and [x["name"] for x in s["statements"]] == ["escaped.csv"] and os.path.exists(os.path.join(data, "statements", "escaped.csv"))
              and not os.path.exists(os.path.join(d, "escaped.csv")), f"a statement's name stays in the statements folder: {s.get('statements') if st == 200 else s}")
        check(c.j("POST", "/api/statement?name=notes.txt", "\x00\x01 not a table", raw=True)[0] == 400, "not a CSV: refused")
        # A failed re-upload under the same name leaves the statement that was there.
        st, s = c.j("GET", "/api/state")
        before = {x["name"]: x["rows"] for x in s.get("statements", [])}
        st, _ = c.j("POST", "/api/statement?name=escaped.csv", "\x00\x01 not a table", raw=True)
        st2, s = c.j("GET", "/api/state")
        after = {x["name"]: x["rows"] for x in s.get("statements", [])}
        check(st == 400 and after == before and after.get("escaped.csv", 0) > 0,
              f"an unreadable upload under the same name: refused, the statement already there kept: {before} -> {after}")

        st, rep = c.j("POST", "/api/report", {})
        check(st == 200 and len(rep.get("files", [])) == 4, f"the report: {str(rep)[:300]}")
        texts = ""
        for f in rep.get("files", []):
            st, body, hdr = c.req("GET", "/api/file?name=" + f["name"])
            check(st == 200 and "attachment" in hdr.get("Content-Disposition", ""), f"download {f['name']}: {st}")
            texts += body
        check("HubSpot" in texts and "Calendly" in texts and "QuickBooks" in texts, "the included tools are in the files")
        for gone in ("TESCO", "Tesco", "NETFLIX", "Netflix", "OpenAI", "ChatGPT", "chatgpt", "Salesforce"):
            check(gone not in texts, f"{gone}: not in any file (unknown merchant, personal, or skipped)")
        check("not the limit" in texts and "applications-log.csv" in texts, "the brief, with its limits section and the log it points to")
        check(c.req("GET", "/api/file?name=../state.json")[0] == 404 and c.req("GET", "/api/file?name=state.json")[0] == 404, "only the report's files")

        # The dashboard: use by week from the scan, joined with the report's prices; personal and skipped never shown.
        check(c.req("GET", "/api/dashboard", token=False)[0] == 403, "the dashboard needs the token")
        st, dash = c.j("GET", "/api/dashboard")
        rows = {t["vendor"]: t for t in dash.get("tools", [])} if st == 200 else {}
        check(st == 200 and len(dash.get("weeks", [])) == 13 == len(dash.get("weekly_hours", [])), f"the dashboard: 13 weeks: {str(dash)[:300]}")
        check({"HubSpot", "Calendly", "QuickBooks"} <= set(rows) and "OpenAI" not in rows and "Salesforce" not in rows,
              f"the tools shown, not the personal or skipped ones: {sorted(rows)}")
        hs = rows.get("HubSpot", {})
        check(hs.get("monthly") == 45 and hs.get("action") and abs(sum(hs.get("weekly_hours", [])) - hs.get("hours", -1)) < 0.05 and hs.get("hours", 0) > 0,
              f"HubSpot: its price and verdict from the report, its weeks add up: {hs}")
        check(dash.get("money", {}).get("monthly_spend", 0) > 0 and dash.get("report_stamp") == rep.get("stamp"), f"the report's figures: {dash.get('money')}")
        check("hubspot.com" not in json.dumps(dash) and "chatgpt" not in json.dumps(dash), "no address in the dashboard")
        # Findings and Plans, from the same report: steps ticked off are dated and counted as saved, on the Dashboard too.
        st, pl = c.j("GET", "/api/plans")
        steps = [x for p in pl.get("plans", []) for x in p["steps"]] if st == 200 else []
        found = {i["vendor"] for g in pl.get("findings", []) for i in g["items"]} if st == 200 else set()
        check(found and "OpenAI" not in found and "Salesforce" not in found, f"findings: only the tools included: {sorted(found)}")
        tm = pl.get("time", {})
        names = {x for pr in tm.get("pairs", []) for x in (pr["a"], pr["b"])}
        check(tm.get("hours_week", 0) > 0 and tm.get("switches", 0) > 0 and names and "OpenAI" not in names,
              f"time: hours and switching, only between the tools included (OpenAI is personal): {tm}")
        check(all("time_back_week" in x for x in pl.get("plans", [])), "each plan says the back-and-forth it removes")
        check(c.j("GET", "/api/dashboard")[1].get("time", {}).get("switches") == tm.get("switches"), "the Dashboard has the same time")
        saver = next((x for x in steps if isinstance(x.get("saves"), (int, float)) and x["saves"] > 0), None)
        check(saver is not None and pl.get("saved_monthly") == 0, f"a step that saves money, none done yet: {steps}")
        if saver:
            st, pl2 = c.j("POST", "/api/plans/step", {"id": saver["id"], "done": True})
            done = next((x for p in pl2.get("plans", []) for x in p["steps"] if x["id"] == saver["id"]), {})
            check(st == 200 and done.get("done") == "2026-11-30" and pl2.get("saved_monthly") == saver["saves"], f"ticked off: dated, and saved: {done} {pl2.get('saved_monthly')}")
            st, dash2 = c.j("GET", "/api/dashboard")
            check(dash2.get("money", {}).get("saved_monthly") == saver["saves"], f"the Dashboard counts it: {dash2.get('money')}")
            st, pl3 = c.j("POST", "/api/plans/step", {"id": saver["id"], "done": False})
            check(st == 200 and pl3.get("saved_monthly") == 0, "and unticked")
        check(c.j("POST", "/api/plans/step", {"id": "cancel:Nothing", "done": True})[0] == 400 and c.j("POST", "/api/plans/step", {"id": "x"})[0] == 400,
              "only a step of the plans shown, with done: true or false")
    finally:
        p.terminate()
        p.wait(timeout=10)

    p, host, token = start(d, data)
    try:
        c = Client(host, token)
        st, s = c.j("GET", "/api/state")
        dec = {t["vendor"]: t["decision"] for t in s.get("tools", [])}
        check(dec.get("OpenAI") == "personal" and s.get("report") is not None, f"after a restart: choices and the report kept: {dec}")
        check(c.req("GET", "/api/state", token="x" * 64)[0] == 403, "the old session's token is no good after a restart")
        # A conversation goes on after a restart: Claude Code resumes its session.
        st, r = c.j("POST", "/api/assistant/send", {"provider": "claude-code", "conversation": claude_conv, "message": "after a restart"})
        ev = run_events(c, r.get("run", "")) if st == 200 else []
        calls = [json.loads(x) for x in open(os.path.join(d, "claude-calls.jsonl")).read().splitlines()]
        check(ev and ev[-1]["k"] == "done" and flag(calls[-1]["argv"], "--resume") == "sess-1", f"carried on after a restart: {ev[-1:]} {r}")
        st, saved = c.j("GET", f"/api/assistant/conversation?id={claude_conv}")
        check(len(saved.get("turns", [])) == 5, "with its new turn saved")
        st, info = c.j("POST", "/api/assistant/conversation/delete", {"id": claude_conv})
        check(st == 200 and claude_conv not in [x["id"] for x in info.get("conversations", [])]
              and not os.path.exists(os.path.join(data, "conversations", claude_conv + ".json")), "deleted")
        check(c.j("POST", "/api/assistant/send", {"provider": "claude-code", "conversation": claude_conv, "message": "x"})[0] == 400, "and gone")
        st, s = c.j("POST", "/api/forget", {})
        check(st == 200 and os.listdir(data) == [] and s.get("tools") == [], f"forget everything: the folder is empty: {os.listdir(data)}")
    finally:
        p.terminate()
        p.wait(timeout=10)

    # A copy that never sends usage data doesn't ask about it.
    p, host, token = start(d, os.path.join(d, "data-off"), dict(os.environ, OPTUM_TELEMETRY_URL="off", OPTUM_UPDATE_URL="off"))
    try:
        c = Client(host, token)
        st, s = c.j("GET", "/api/state")
        check(s.get("telemetry_possible") is False, f"usage data off: the page isn't asked to ask: {s.get('telemetry_possible')}")
        check(c.j("POST", "/api/telemetry", {"consent": True})[0] == 400, "and a yes is refused")
    finally:
        p.terminate()
        p.wait(timeout=10)

    # The person's currency: their region's (from the locale), or their choice; for statements that don't say theirs.
    cenv = {k: v for k, v in os.environ.items() if k not in ("LC_ALL", "LC_MONETARY")}
    cenv.update(LANG="en_US.UTF-8", OPTUM_TELEMETRY_URL="off", OPTUM_UPDATE_URL="off")
    p, host, token = start(d, os.path.join(d, "data-currency"), cenv)
    try:
        c = Client(host, token)
        st, s = c.j("GET", "/api/state")
        check(s.get("currency") == "USD" and s.get("currency_auto") == "USD" and s.get("currency_set") is None, f"en_US: dollars: {s.get('currency')}")
        c.j("POST", "/api/scan", {"browsers": True, "apps": True})
        c.j("POST", "/api/decide", {"vendor": "HubSpot", "decision": "include"})
        c.j("POST", "/api/statement?name=plain.csv", "Date,Description,Amount\n2026-10-03,HUBSPOT INC,45\n2026-11-03,HUBSPOT INC,45\n", raw=True)
        st, rep = c.j("POST", "/api/report", {})
        check(st == 200 and "$45" in rep.get("markdown", ""), "a statement with no currency: priced in the person's own")
        check(c.j("POST", "/api/currency", {"currency": "usd"})[0] == 400 and c.j("POST", "/api/currency", {"currency": "EURO"})[0] == 400, "three capital letters")
        st, s = c.j("POST", "/api/currency", {"currency": "EUR"})
        check(st == 200 and s.get("currency") == "EUR" and s.get("currency_set") == "EUR", f"chosen: {s.get('currency')}")
        st, rep = c.j("POST", "/api/report", {})
        check(st == 200 and "€45" in rep.get("markdown", ""), "the choice is used")
        c.j("POST", "/api/statement?name=plain.csv", "Date,Description,Amount,Currency\n2026-10-03,HUBSPOT INC,45,GBP\n2026-11-03,HUBSPOT INC,45,GBP\n", raw=True)
        st, rep = c.j("POST", "/api/report", {})
        check(st == 200 and "£45" in rep.get("markdown", ""), "a statement that says its currency keeps it")
        st, s = c.j("POST", "/api/currency", {"currency": ""})
        check(st == 200 and s.get("currency") == "USD" and s.get("currency_set") is None, "back to the region's")
    finally:
        p.terminate()
        p.wait(timeout=10)

    # Beta usage data, to a stand-in address.
    data2 = os.path.join(d, "data2")
    tenv = dict(os.environ, OPTUM_TELEMETRY_URL="https://telemetry.example.test/v1/events", OPTUM_UPDATE_URL="off")
    p, host, token = start(d, data2, tenv)
    try:
        c = Client(host, token)
        st, _, hdr = c.req("GET", "/", token=False)
        check("connect-src 'self' https://telemetry.example.test;" in hdr.get("Content-Security-Policy", ""), f"the page may reach the telemetry address only: {hdr.get('Content-Security-Policy')}")
        st, s = c.j("GET", "/api/state")
        check(s.get("telemetry") is None and s.get("telemetry_possible") is True, "not asked yet, and can be")
        outbox = lambda: c.j("GET", "/api/telemetry/outbox")[1]  # noqa: E731
        c.j("POST", "/api/scan", {"browsers": True, "apps": True})
        check(outbox().get("events") == [], "before a yes, nothing is queued")
        st, s = c.j("POST", "/api/telemetry", {"consent": True})
        check(st == 200 and s.get("telemetry") is True, "yes")
        events = outbox()["events"]
        check([e["event"] for e in events] == ["start"] and outbox()["url"] == "https://telemetry.example.test/v1/events", f"a start event: {events}")
        c.j("POST", "/api/scan", {"browsers": True, "apps": True})
        for v, dcs in (("HubSpot", "include"), ("Calendly", "include"), ("OpenAI", "personal"), ("Salesforce", "exclude"), ("Slack", "include")):
            c.j("POST", "/api/decide", {"vendor": v, "decision": dcs})
        c.j("POST", "/api/add", {"name": "quickbooks"})
        c.j("POST", "/api/add", {"name": "Family Ledger Pro"})
        c.j("POST", "/api/statement?name=bank.csv", "Date,Description,Amount,Currency\n2026-11-03,HUBSPOT INC,45,GBP\n2026-11-04,TESCO STORES 1234,42.10,GBP\n", raw=True)
        c.j("POST", "/api/report", {})
        c.j("POST", "/api/forget", {})
        events += outbox()["events"]
        kinds = [e["event"] for e in events]
        check(kinds == ["start", "scan", "report", "forget"], f"the events: {kinds}")
        scan = next((e for e in events if e["event"] == "scan"), {})
        check("vendors" not in scan.get("data", {}) and scan.get("data", {}).get("found", 0) >= 5, f"a scan: counts only, no names: {scan}")
        report = next((e for e in events if e["event"] == "report"), {}).get("data", {})
        check(sorted(report.get("vendors", [])) == ["Calendly", "HubSpot", "QuickBooks", "Slack"] and report.get("personal") == 1 and report.get("skipped") == 1
              and report.get("added_unknown") == 1 and report.get("statement") is True, f"a report: the included catalog names and counts: {report}")
        # The events' content, without the random install id (32 hex characters can hold "45" by chance).
        text = json.dumps([{k: v for k, v in e.items() if k != "install"} for e in events])
        for gone in ("OpenAI", "Salesforce", "Family Ledger", "TESCO", "42.1", "45", "/", "\\", "@", d):
            check(gone not in text.replace("https://", ""), f"not in the usage data: {gone!r}")
        check(len({e["install"] for e in events}) == 1 and all(len(e["install"]) == 32 for e in events), "one random install id")
        node = subprocess.run(["node", "--version"], capture_output=True, text=True) if __import__("shutil").which("node") else None
        if node and node.returncode == 0:
            worker = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "telemetry", "src", "worker.js")
            r = subprocess.run(["node", "--input-type=module", "-e",
                                f"import {{ check }} from {json.dumps('file://' + os.path.abspath(worker))};"
                                "const es = JSON.parse(process.argv[1]); const bad = es.map(check).filter(Boolean); console.log(JSON.stringify(bad));", json.dumps(events)],
                               capture_output=True, text=True)
            check(r.returncode == 0 and r.stdout.strip() == "[]", f"every event passes the Worker's checks: {r.stdout} {r.stderr[-300:]}")
        st, s = c.j("GET", "/api/state")
        check(s.get("telemetry") is None, "after forget everything: asked again, the id gone")
        c.j("POST", "/api/telemetry", {"consent": False})
        c.j("POST", "/api/scan", {"browsers": True, "apps": True})
        check(outbox().get("events") == [], "after no: nothing queued")
    finally:
        p.terminate()
        p.wait(timeout=10)

print("app: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
