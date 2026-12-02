#!/usr/bin/env python3
"""optum check-service, the gate's security check (docs/plans/end-goal-gaps.md, gap 6): a planted service
with each flaw, in Python and in JavaScript, is caught rule by rule (a secret's value masked in the
report), a clean service passes, a reviewed dependency can be allowed; comments don't count.
(optum generate runs the same check on everything it writes: the generate tests pass through it.)

    check_service_security.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731
KEY = "sk_live_" + "4eC39HqLyjWDarjtT1zdp7dc"  # split so this test file isn't itself a finding

with tempfile.TemporaryDirectory() as d:
    bad, good = os.path.join(d, "bad"), os.path.join(d, "good")
    os.makedirs(bad), os.makedirs(good)
    open(os.path.join(bad, "service.py"), "w").write(f'''import os
import pickle
import subprocess
import leftpad_tools
STRIPE = "{KEY}"
password = "hunter2hunter2"
def handle(order, cur, blob, cmd):
    cur.execute(f"select * from orders where id = {{order}}")
    cur.execute("select * from t where name = '%s'" % order)
    eval(order)
    pickle.loads(blob)
    subprocess.run(cmd, shell=True)
    return requests.get("https://x", verify=False)
# eval(this is only a comment)
''')
    open(os.path.join(bad, "worker.js"), "w").write('''const { exec } = require("child_process");
const fancy = require("left-pad");
async function run(db, id, code) {
  await db.query(`select * from orders where id = ${id}`);
  eval(code);
  return fetch("https://x", { agent: new (require("node:https").Agent)({ rejectUnauthorized: false }) });
}
''')
    open(os.path.join(good, "service.py"), "w").write('''import json
import os
import requests
import helpers  # the service's own module
def handle(order, cur):
    cur.execute("select * from orders where id = %s", (order,))
    return requests.get(os.environ["SHOP_URL"], timeout=10).json()
''')
    open(os.path.join(good, "helpers.py"), "w").write("def x():\n    return 1\n")
    open(os.path.join(good, "service.js"), "w").write('''"use strict";
const http = require("node:http");
const https = require("https");  // Node's own, without the prefix
const helpers = require("./helpers");
async function run(db, id) {
  return db.query("select * from orders where id = $1", [id]);
}
''')
    r = subprocess.run([OPTUM, "check-service", bad, "-f", "json"], capture_output=True, text=True)
    rep = json.loads(r.stdout)
    check(r.returncode == 1 and not rep["passed"], "the planted service fails (exit 1)")
    got = {(f["file"], f["rule"]) for f in rep["findings"]}
    for want in [("service.py", "stripe-key"), ("service.py", "literal-secret"), ("service.py", "sql-string"), ("service.py", "eval"),
                 ("service.py", "deserialise"), ("service.py", "shell"), ("service.py", "tls-off"), ("service.py", "dependency"),
                 ("worker.js", "shell"), ("worker.js", "dependency"), ("worker.js", "sql-string"), ("worker.js", "eval"), ("worker.js", "tls-off")]:
        check(want in got, f"caught: {want}")
    check(sum(1 for f in rep["findings"] if f["file"] == "service.py" and f["rule"] == "sql-string") == 2, "both SQL strings (an f-string and %)")
    check(not any(f["line"] == 15 for f in rep["findings"]), "a comment isn't a finding")
    check(KEY not in r.stdout, "the secret's value is masked in the report")
    deps = {f["text"] for f in rep["findings"] if f["rule"] == "dependency"}
    check(deps == {"leftpad_tools", "left-pad"}, f"modules from outside the standard library and the store (Node's own child_process is the shell rule's): {deps}")
    g = subprocess.run([OPTUM, "check-service", good, "-f", "json"], capture_output=True, text=True)
    check(g.returncode == 0 and json.loads(g.stdout)["passed"], f"a clean service passes: {g.stdout[-300:]}")
    os.remove(os.path.join(bad, "worker.js"))
    open(os.path.join(good, "extra.py"), "w").write("import leftpad_tools\n")
    a = subprocess.run([OPTUM, "check-service", good, "--allow", "leftpad_tools", "-f", "json"], capture_output=True, text=True)
    check(a.returncode == 0, f"a reviewed dependency can be allowed: {a.stdout[-200:]}")
    md = subprocess.run([OPTUM, "check-service", good], capture_output=True, text=True).stdout
    check("**failed**" in md and "Not checked" in md, "the report says what it didn't check")

print("service security check: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
