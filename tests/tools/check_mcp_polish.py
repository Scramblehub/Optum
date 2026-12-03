#!/usr/bin/env python3
"""optum mcp polish (docs/plans/polish-layer.md): the polish session's MCP server on a stack, driven
as a client would. A generated service in a git repository; the session opens a working branch.
files leaves out secrets and recordings; structure compares the graph at the start with now; read serves code but not a secret; gate passes (security
and provenance); write commits a rename with its reason on the working branch and logs it in the
service's polish.jsonl (provenance then counts it); writes to the access policy, plan.json, a secret
or outside the stack are refused; a link inside the stack (to a folder or a file outside, or nested a
folder down) is refused for reading and writing alike; test runs the stack's tests; changes lists the session; main is
untouched; every call is in the audit chain.

    check_mcp_polish.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
STORE = os.path.join(ROOT, "Core", "store")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
run = lambda *a, **k: subprocess.run([OPTUM, *a], capture_output=True, text=True, **k)  # noqa: E731

S = "3 of 3 orders"
plan = {"target": "py:sync", "case": "shop orders", "cases": 3, "questions": [], "lifecycle": ["pending", "paid"], "preconditions": [],
        "steps": [{"n": 1, "system": "crm", "operation": "POST /contacts", "label": "the contact", "access": "write",
                   "fields": [{"path": "body.email", "source": {"kind": "copy", "from": "order.email"}, "support": S}]}]}
answers = {"target": "py:sync", "service": "sync", "systems": {"shop": {"kind": "rest", "url_env": "SHOP_URL"}, "crm": {"kind": "rest", "url_env": "CRM_URL"}},
           "case_read": {"system": "shop", "path": "/orders/{}", "why": "the order"},
           "answers": {"trigger": {"event": {"path": "/e", "type": "paid", "case_id": "id", "key": "id"}, "why": "on payment"}}}

with tempfile.TemporaryDirectory() as d:
    stack = os.path.join(d, "stack")
    pf, af, bench = os.path.join(d, "plan.json"), os.path.join(d, "answers.json"), os.path.join(d, "bench.jsonl")
    json.dump(plan, open(pf, "w"))
    json.dump(answers, open(af, "w"))
    run("audit", "init-test-bench", bench)
    h = run("generate", "--plan", pf, "--hash").stdout.strip()
    run("audit", "approve-test", bench, "--stage", "plan:py:sync", "--step", h, "--reason", "test")
    r = run("generate", "--plan", pf, "--answers", af, "--audit", bench, "--store", STORE, "-o", os.path.join(stack, "sync"), "--test-bench")
    if r.returncode:
        sys.exit(f"generate: {r.stderr[-300:]}")
    os.makedirs(os.path.join(stack, "recordings"))
    open(os.path.join(stack, "recordings", "shop.jsonl"), "w").write('{"email": "someone@example.com"}\n')
    open(os.path.join(stack, ".env"), "w").write("CRM_TOKEN=not-a-real-one\n")
    open(os.path.join(stack, "access-policy.json"), "w").write('{"roles": {}}\n')
    open(os.path.join(stack, "test_ok.py"), "w").write("import sys\nprint('stack tests ran')\n")
    g = lambda *a: subprocess.run(["git", "-C", stack, *a], capture_output=True, text=True, check=True).stdout  # noqa: E731
    g("init", "-q", "-b", "main")
    g("-c", "user.name=t", "-c", "user.email=t@example.invalid", "add", "-A")
    g("-c", "user.name=t", "-c", "user.email=t@example.invalid", "commit", "-q", "-m", "generated")
    main_head = g("rev-parse", "main").strip()
    svc = open(os.path.join(stack, "sync", "service.py")).read()
    # Links, untracked, pointing out of the stack.
    outside = os.path.join(d, "outside")
    os.makedirs(outside)
    open(os.path.join(outside, "notes.txt"), "w").write("outside the stack\n")
    os.symlink(outside, os.path.join(stack, "config"))
    os.symlink(os.path.join(outside, "notes.txt"), os.path.join(stack, "sync", "peek.txt"))
    os.makedirs(os.path.join(stack, "deep"))
    os.symlink(outside, os.path.join(stack, "deep", "a"))

    audit = os.path.join(d, "audit.jsonl")
    call = lambda i, name, args=None: {"jsonrpc": "2.0", "id": i, "method": "tools/call", "params": {"name": name, "arguments": args or {}}}  # noqa: E731
    msgs = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18"}},
            {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
            call(3, "files"),
            call(4, "read", {"path": "sync/service.py"}),
            call(5, "read", {"path": ".env"}),
            call(6, "gate"),
            call(7, "write", {"path": "sync/service.py", "content": svc + "\n# The contact is the shop's customer, in the CRM.\n", "why": "say what the contact is"}),
            call(8, "write", {"path": "access-policy.json", "content": "{}", "why": "x"}),
            call(9, "write", {"path": "sync/plan.json", "content": "{}", "why": "x"}),
            call(10, "write", {"path": "../escape.txt", "content": "x", "why": "x"}),
            call(11, "write", {"path": ".env", "content": "x", "why": "x"}),
            call(12, "test"),
            call(13, "changes"),
            call(14, "read", {"path": "recordings/shop.jsonl"}),
            call(15, "structure"),
            call(16, "summary", {"note": "names only, one comment"}),
            call(17, "read", {"path": "config/notes.txt"}),
            call(18, "read", {"path": "sync/peek.txt"}),
            call(19, "read", {"path": "deep/a/notes.txt"}),
            call(20, "write", {"path": "config/new.txt", "content": "x", "why": "x"}),
            call(21, "write", {"path": "sync/peek.txt", "content": "x", "why": "x"})]
    p = subprocess.run([OPTUM, "mcp", "polish", "--stack", stack, "--branch", "polish/s1", "--test", sys.executable + " test_ok.py",
                        "--store", STORE, "--audit", audit, "--as", "Optum engineer"],
                       input="".join(json.dumps(m) + "\n" for m in msgs), capture_output=True, text=True, timeout=120)
    check(p.returncode == 0, f"the session ends with stdin: {p.returncode} {p.stderr[-300:]}")
    by = {m.get("id"): m for m in (json.loads(x) for x in p.stdout.splitlines() if x.strip())}
    res = lambda i: by.get(i, {}).get("result", {})  # noqa: E731
    text = lambda i: res(i).get("content", [{}])[0].get("text", "")  # noqa: E731
    val = lambda i: json.loads(text(i)) if not res(i).get("isError") else None  # noqa: E731

    names = sorted(t["name"] for t in res(2).get("tools", []))
    check(names == ["changes", "files", "gate", "read", "structure", "summary", "test", "write"], f"the tools: {names}")
    sm = val(16) or {}
    check(sm.get("written") == "POLISH-SUMMARY.md" and sm.get("gate_passed") is True and sm.get("structure_same") is True and sm.get("changes") == 1,
          f"the session's summary: {text(16)[:400]}")
    st = val(15) or {}
    check(st.get("same") is True, f"a comment added: the structure is the same: {text(15)[:400]}")
    check("optum-structure" not in g("worktree", "list"), "the structure check's worktree is gone")
    files = val(3) or []
    check("sync/service.py" in files and ".env" not in files and not any("recordings" in f for f in files), f"files, no secrets or recordings: {files}")
    check("def " in text(4) and not res(4).get("isError"), "read serves the code")
    check(res(5).get("isError") and "secret" in text(5), f"a secret isn't served: {text(5)}")
    check(res(14).get("isError") and "values" in text(14), f"recordings aren't served: {text(14)}")
    gate = val(6) or {}
    check(gate.get("passed") is True, f"the gate passes on the generated stack: {json.dumps(gate)[:600]}")
    w = val(7) or {}
    check(w.get("changed") is True and w.get("commit"), f"the write is committed: {text(7)}")
    check(res(8).get("isError") and "customer" in text(8), f"the access policy isn't written: {text(8)}")
    check(res(9).get("isError") and "generator" in text(9), f"plan.json isn't written: {text(9)}")
    check(res(10).get("isError") and "inside the stack" in text(10), f"outside the stack isn't written: {text(10)}")
    check(res(11).get("isError") and "secret" in text(11), f"a secret isn't written: {text(11)}")
    check(not os.path.exists(os.path.join(d, "escape.txt")), "nothing written outside")
    for i, what in ((17, "a folder link"), (18, "a file link"), (19, "a nested folder link")):
        check(res(i).get("isError") and "link" in text(i) and "outside the stack" not in text(i), f"read through {what} refused: {text(i)}")
    for i, what in ((20, "a folder link"), (21, "a file link")):
        check(res(i).get("isError") and "link" in text(i), f"write through {what} refused: {text(i)}")
    check(sorted(os.listdir(outside)) == ["notes.txt"] and open(os.path.join(outside, "notes.txt")).read() == "outside the stack\n",
          "nothing written through a link")
    t = val(12) or {}
    check(t.get("passed") is True and "stack tests ran" in t.get("out", ""), f"the stack's tests ran: {t}")
    ch = val(13) or {}
    check([c["message"] for c in ch.get("commits", [])] == ["polish: say what the contact is"], f"changes: the session's commits: {ch}")
    summ = g("show", "polish/s1:POLISH-SUMMARY.md")
    check("say what the contact is" in summ and "gate: passed" in summ and "names and places only" in summ and "names only, one comment" in summ,
          f"the summary on the branch: {summ[:500]}")

    check(g("rev-parse", "main").strip() == main_head, "main is untouched")
    check(g("rev-parse", "--abbrev-ref", "HEAD").strip() == "polish/s1", "the stack is on the working branch")
    check(g("show", "polish/s1:access-policy.json").strip() == '{"roles": {}}', "the access policy is as it was")
    log = [json.loads(x) for x in open(os.path.join(stack, "sync", "polish.jsonl"))]
    check(len(log) == 1 and log[0]["why"] == "say what the contact is", f"the service's polish log: {log}")
    pv = json.loads(run("provenance", os.path.join(stack, "sync"), "--store", STORE, "-f", "json").stdout or "{}")
    check(isinstance(pv.get("polish"), list) and len(pv["polish"]) == 1, f"provenance counts the polish change: {pv.get('polish')}")

    v = run("audit", "verify", audit)
    entries = [json.loads(x) for x in open(audit)]
    check(v.returncode == 0 and len(entries) == 38, f"every tool call in the audit chain, an intent and an outcome each, which verifies: {len(entries)} {v.stdout}{v.stderr}")
    check(sum(1 for e in entries if e.get("detail", {}).get("failed")) == 11, "the refusals are recorded as failed")

    r = subprocess.run([OPTUM, "mcp", "polish", "--stack", stack, "--audit", os.path.join(stack, "audit.jsonl"), "--as", "x"], input="", capture_output=True, text=True)
    check(r.returncode == 2 and "inside the stack" in r.stderr, f"an audit log inside the stack is refused: {r.stderr[-200:]}")

    # An operation started with no outcome recorded (the process died mid-call) is listed when a session opens.
    last = entries[-1]
    lines = open(audit).read().splitlines()
    open(audit, "w").write("\n".join(lines[:-1]) + "\n")  # drop the last outcome: its intent is left alone
    r = subprocess.run([OPTUM, "mcp", "polish", "--stack", stack, "--branch", "polish/s1", "--audit", audit, "--as", "x"], input="", capture_output=True, text=True)
    check("started with no record of how it ended" in r.stderr and last["action"] in r.stderr, f"an unfinished operation is listed: {r.stderr[-300:]}")

    open(os.path.join(stack, "sync", "service.py"), "a").write("# dirty\n")
    r = subprocess.run([OPTUM, "mcp", "polish", "--stack", stack, "--audit", audit, "--as", "x"], input="", capture_output=True, text=True)
    check(r.returncode != 0 and "uncommitted" in r.stderr, f"a stack with uncommitted changes isn't opened: {r.stderr[-200:]}")

print("mcp polish: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
