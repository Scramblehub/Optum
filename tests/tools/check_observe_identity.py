#!/usr/bin/env python3
"""optum-observe's process identity (--identify, no eBPF, no privileges), on a Python script started
by a shell with a secret on its command line: the script and its hash, the interpreter's hash and
build-id, its package (where dpkg is the package manager), the shell that started it; the secret
nowhere.

    check_observe_identity.py OPTUM_OBSERVE_BINARY"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

OBS = sys.argv[1]
fails = []
check = lambda c, w: c or fails.append(w)  # noqa: E731
with tempfile.TemporaryDirectory() as d:
    script = os.path.join(d, "crm_like.py")
    open(script, "w").write("import time\ntime.sleep(120)\n")  # killed when done; long enough for a slow (sanitizer) build under load
    shell = subprocess.Popen(["sh", "-c", f"{sys.executable} {script} --token SECRET-VALUE; true"], stderr=subprocess.DEVNULL)
    try:
        pid = None
        # The shell's child once it is the script (under load, pgrep can find it forked but not yet
        # exec'd: still a copy of the shell, its identity not the script's).
        for _ in range(100):
            out = subprocess.run(["pgrep", "-P", str(shell.pid)], capture_output=True, text=True).stdout.split()
            if out:
                try:
                    if script.encode() in open(f"/proc/{out[0]}/cmdline", "rb").read():
                        pid = out[0]
                        break
                except OSError:
                    pass
            time.sleep(0.1)
        check(pid, "the script started")
        r = subprocess.run([OBS, "--identify", pid or "0"], capture_output=True, text=True)
        ident = json.loads(r.stdout or "{}")
    finally:
        subprocess.run(["pkill", "-P", str(shell.pid)])
        shell.wait()
    check(ident.get("program") == script, f"the script: {ident.get('program')}")
    check(ident.get("program_sha256") == hashlib.sha256(open(script, "rb").read()).hexdigest(), "the script's hash")
    exe = os.path.realpath(sys.executable)
    check(ident.get("exe_sha256") == hashlib.sha256(open(exe, "rb").read()).hexdigest(), "the interpreter's hash")
    check(len(ident.get("exe_build_id", "")) >= 16, f"the interpreter's build-id: {ident.get('exe_build_id')}")
    if os.path.isdir("/var/lib/dpkg/info") and subprocess.run(["dpkg", "-S", exe], capture_output=True).returncode == 0:
        check(ident.get("package", "").startswith("python3"), f"the interpreter's package: {ident.get('package')}")
    check((ident.get("started_by") or [None])[0] in ("sh", "dash", "bash"), f"started by the shell: {ident.get('started_by')}")
    check("SECRET-VALUE" not in r.stdout, "the command line's secret isn't recorded")
# The files the TLS probes would go on: Node's own binary (it exports OpenSSL), a Python's libssl once
# it imports ssl, nothing for a Python that doesn't.
def tls_files(cmd):
    proc = subprocess.Popen(cmd)
    time.sleep(0.8)
    try:
        return json.loads(subprocess.run([OBS, "--tls-files", str(proc.pid)], capture_output=True, text=True).stdout or "[]")
    finally:
        proc.kill()
        proc.wait()


got = tls_files([sys.executable, "-c", "import ssl, time; time.sleep(5)"])
check(len(got) == 1 and "/root/" in got[0] and os.path.basename(got[0]).startswith("libssl.so"), f"Python with ssl: its libssl: {got}")
check(tls_files([sys.executable, "-c", "import time; time.sleep(5)"]) == [], "Python without ssl: nothing")
node = shutil.which("node")
if node:
    got = tls_files([node, "-e", "setTimeout(() => {}, 5000)"])
    check(got and got[0].endswith(os.path.realpath(node)), f"Node: its own binary: {got}")

# The options parse: --selftest and a scope reach loading the eBPF programs (which needs root), never
# the usage text; an unknown option gets it.
for args in (["--selftest"], ["--comm", "x"]):
    r = subprocess.run([OBS, *args], capture_output=True, text=True, timeout=30)
    check("usage:" not in r.stderr, f"{args} parses: {r.stderr[:200]}")
check("usage:" in subprocess.run([OBS, "--bogus"], capture_output=True, text=True).stderr, "an unknown option gets the usage")

if fails:
    print("FAIL:\n  " + "\n  ".join(fails))
    sys.exit(1)
print("identity: script and hash, interpreter hash, build-id and package, the shell above; no arguments")
