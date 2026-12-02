#!/usr/bin/env bash
# In the lab VM: one Python plateau repository's tests, run under the kernel observer (optum-observe
# --calls): the plateau loop's ground truth, an Optum trace of every call between the repository's own
# functions. Needs root (optum-observe), CPython 3.12 at /usr/bin/python3.12.
#
#   tools/lab/plateau_py.sh NAME ROOT_REL [TEST_ARGS...]
#     NAME       the checkout in ~/repos/NAME
#     ROOT_REL   the package directory recorded, relative to the checkout (the converter's --root)
#     TEST_ARGS  pytest's arguments (default: tests)
# Writes ~/results/NAME.obs.json (the trace) and ~/results/NAME.json (edges, time, the tests' result).
set -euo pipefail
NAME=$1 ROOT_REL=$2
shift 2
ARGS=("${@:-tests}")
OPTUM="$(cd "$(dirname "$0")/../.." && pwd)"
REPO="$HOME/repos/$NAME" ROOT="$HOME/repos/$NAME/$ROOT_REL" VENV="$HOME/venvs/$NAME" OUT="$HOME/results"
mkdir -p "$OUT" "$HOME/venvs"
log() { echo "[$NAME] $*" >&2; }

if [[ ! -x "$VENV/bin/python" ]]; then
  python3 -m venv "$VENV"
  # The repository itself, pytest, and its test dependencies (the "tests" dependency group or extra).
  deps=$("$VENV/bin/python" - "$REPO/pyproject.toml" <<'PY'
import sys, tomllib
try:
    d = tomllib.load(open(sys.argv[1], "rb"))
except OSError:
    sys.exit(0)
out = []
for k in ("tests", "test", "testing"):
    out += [x for x in d.get("dependency-groups", {}).get(k, []) if isinstance(x, str)]
    out += d.get("project", {}).get("optional-dependencies", {}).get(k, [])
print("\n".join(out))
PY
)
  SETUPTOOLS_SCM_PRETEND_VERSION=0.0.0 "$VENV/bin/pip" install -q -e "$REPO" pytest >&2
  if [[ -n "$deps" ]]; then mapfile -t D <<<"$deps"; "$VENV/bin/pip" install -q "${D[@]}" >&2 || log "some test dependencies didn't install"; fi
fi

cd "$REPO"
PYTEST=("$VENV/bin/python" -m pytest -q -p no:cacheprovider "${ARGS[@]}")
log "observer"
t0=$(date +%s)
# The calls layer of the C++ observer, on the test run's process tree (it runs as this user).
sudo "$OPTUM/build/release/Core/observe/optum-observe" --calls-only --python /usr/bin/python3.12 \
  -- /usr/bin/env PYTHONPERFSUPPORT=1 HOME="$HOME" "${PYTEST[@]}" > "$OUT/$NAME.calls.json" 2> "$OUT/$NAME.obs.log" || true
t1=$(date +%s)
"$VENV/bin/python" "$OPTUM/Core/observe/lang/python/py_calls_to_trace.py" "$OUT/$NAME.calls.json" --root "$ROOT" -o "$OUT/$NAME.obs.json" 2> "$OUT/$NAME.conv.log"
python3 - "$OUT/$NAME.obs.json" "$NAME" $((t1 - t0)) "$OUT/$NAME.obs.log" > "$OUT/$NAME.json" <<'PY'
import json, re, sys
obs_f, name, obs_s, obs_log = sys.argv[1:]
d = json.load(open(obs_f))
m = re.findall(r"(\d+ (?:passed|failed)[^\n]*)", open(obs_log, errors="replace").read())
print(json.dumps({"repo": name, "observed_edges": len(d["calls"]), "observer_seconds": int(obs_s),
                  "tests": m[-1] if m else "?", "observer_stats": d.get("stats")}, indent=1))
PY
log "done: $(python3 -c "import json; d=json.load(open('$OUT/$NAME.json')); print(d['observed_edges'], 'observed edges in', d['observer_seconds'], 's;', d['tests'])")"
