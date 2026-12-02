#!/usr/bin/env python3
"""optum structure (docs/plans/polish-layer.md §2): a polish change that only renames or moves leaves the
graph the same apart from names and places. Python and JavaScript: functions renamed and one moved to
another file come out the same, each rename and move listed; an endpoint changed, a new call to an
outside system, a call dropped, the same endpoint called with another method (POST to PUT) or with
other body fields is a behaviour change, with what's outside the code that is no
longer, or newly, reached. Graph JSON files work as well as folders.

    check_structure.py OPTUM_BINARY"""
import json
import os
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731

PY = {
    "before": {"app.py": "import requests\n\ndef fetch_order(oid):\n    return requests.get('http://shop/orders/' + str(oid)).json()\n\n"
                         "def push_contact(order):\n    requests.post('http://crm/contacts', json={'email': order['email']})\n\n"
                         "def run(oid):\n    o = fetch_order(oid)\n    push_contact(o)\n"},
    "renamed": {"app.py": "import requests\nfrom crm import send_contact\n\ndef load_order(order_id):\n    return requests.get('http://shop/orders/' + str(order_id)).json()\n\n"
                          "def handle_order(order_id):\n    order = load_order(order_id)\n    send_contact(order)\n",
                "crm.py": "import requests\n\ndef send_contact(order):\n    requests.post('http://crm/contacts', json={'email': order['email']})\n"},
    "endpoint": {"app.py": "import requests\n\ndef fetch_order(oid):\n    return requests.get('http://shop/orders/' + str(oid)).json()\n\n"
                           "def push_contact(order):\n    requests.post('http://crm/leads', json={'email': order['email']})\n\n"
                           "def run(oid):\n    o = fetch_order(oid)\n    push_contact(o)\n"},
    "put": {"app.py": "import requests\n\ndef fetch_order(oid):\n    return requests.get('http://shop/orders/' + str(oid)).json()\n\n"
                      "def push_contact(order):\n    requests.put('http://crm/contacts', json={'email': order['email']})\n\n"
                      "def run(oid):\n    o = fetch_order(oid)\n    push_contact(o)\n"},
    "fields": {"app.py": "import requests\n\ndef fetch_order(oid):\n    return requests.get('http://shop/orders/' + str(oid)).json()\n\n"
                         "def push_contact(order):\n    requests.post('http://crm/contacts', json={'email': order['email'], 'phone': order['phone']})\n\n"
                         "def run(oid):\n    o = fetch_order(oid)\n    push_contact(o)\n"},
    "dropped": {"app.py": "import requests\n\ndef fetch_order(oid):\n    return requests.get('http://shop/orders/' + str(oid)).json()\n\n"
                          "def push_contact(order):\n    requests.post('http://crm/contacts', json={'email': order['email']})\n\n"
                          "def run(oid):\n    o = fetch_order(oid)\n"},
}
JS = {
    "before": {"app.js": "async function fetchOrder(id) { return (await fetch('http://shop/orders/' + id)).json(); }\n"
                         "async function pushContact(o) { await fetch('http://crm/contacts', {method: 'POST', body: JSON.stringify(o)}); }\n"
                         "async function run(id) { const o = await fetchOrder(id); await pushContact(o); }\nmodule.exports = { run };\n"},
    "renamed": {"app.js": "const { sendContact } = require('./crm');\n"
                          "async function loadOrder(orderId) { return (await fetch('http://shop/orders/' + orderId)).json(); }\n"
                          "async function handleOrder(orderId) { const order = await loadOrder(orderId); await sendContact(order); }\nmodule.exports = { handleOrder };\n",
                "crm.js": "async function sendContact(o) { await fetch('http://crm/contacts', {method: 'POST', body: JSON.stringify(o)}); }\nmodule.exports = { sendContact };\n"},
    "added": {"app.js": "async function fetchOrder(id) { return (await fetch('http://shop/orders/' + id)).json(); }\n"
                        "async function pushContact(o) { await fetch('http://crm/contacts', {method: 'POST', body: JSON.stringify(o)}); }\n"
                        "async function notify(o) { await fetch('http://mail/send', {method: 'POST', body: JSON.stringify(o)}); }\n"
                        "async function run(id) { const o = await fetchOrder(id); await pushContact(o); await notify(o); }\nmodule.exports = { run };\n"},
}

with tempfile.TemporaryDirectory() as d:
    def tree(lang, name, files):
        p = os.path.join(d, lang, name)
        os.makedirs(p)
        for f, text in files.items():
            open(os.path.join(p, f), "w").write(text)
        return p

    dirs = {(lang, n): tree(lang, n, files) for lang, versions in (("py", PY), ("js", JS)) for n, files in versions.items()}

    def diff(a, b):
        r = subprocess.run([OPTUM, "structure", a, b, "-f", "json"], capture_output=True, text=True)
        return r.returncode, json.loads(r.stdout) if r.stdout else {"stderr": r.stderr}

    for lang in ("py", "js"):
        rc, r = diff(dirs[(lang, "before")], dirs[(lang, "renamed")])
        check(rc == 0 and r.get("same") is True, f"{lang}: renames and a move are names and places only: {json.dumps(r)[:600]}")
        check(len(r.get("renamed", [])) == 3 and len(r.get("moved", [])) == 1, f"{lang}: three renames, one move: {r.get('renamed')} {r.get('moved')}")
        rc, r = diff(dirs[(lang, "before")], dirs[(lang, "before")])
        check(rc == 0 and r.get("same") and not r.get("renamed"), f"{lang}: the same code is the same")

    rc, r = diff(dirs[("py", "before")], dirs[("py", "endpoint")])
    check(rc == 1 and r.get("outside_no_longer_reached") == ["http:crm/contacts"] and r.get("outside_newly_reached") == ["http:crm/leads"],
          f"an endpoint changed: {r.get('outside_no_longer_reached')} {r.get('outside_newly_reached')}")
    rc, r = diff(dirs[("py", "before")], dirs[("py", "dropped")])
    check(rc == 1 and r.get("same") is False and not r.get("outside_newly_reached"), f"a call dropped (the same endpoints, another shape): {json.dumps(r)[:400]}")
    for name, what in (("put", "POST to PUT on the same endpoint"), ("fields", "another field sent to the same endpoint")):
        rc, r = diff(dirs[("py", "before")], dirs[("py", name)])
        check(rc == 1 and r.get("same") is False and not r.get("outside_newly_reached"), f"{what}: a behaviour change: {json.dumps(r)[:400]}")
    rc, r = diff(dirs[("js", "before")], dirs[("js", "added")])
    check(rc == 1 and r.get("outside_newly_reached") == ["http:mail/send"], f"a new outside call: {r.get('outside_newly_reached')}")

    gb, ga = os.path.join(d, "b.json"), os.path.join(d, "a.json")
    subprocess.run([OPTUM, "graph", dirs[("py", "before")], "-q", "-o", gb], check=True)
    subprocess.run([OPTUM, "graph", dirs[("py", "renamed")], "-q", "-o", ga], check=True)
    rc, r = diff(gb, ga)
    check(rc == 0 and r.get("same") is True, "graph JSON files work too")
    md = subprocess.run([OPTUM, "structure", dirs[("py", "before")], dirs[("py", "endpoint")]], capture_output=True, text=True).stdout
    check("behaviour change" in md and "`http:crm/leads`" in md, "the markdown report")

print("structure: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
