#!/usr/bin/env bash
# In the lab VM: one Python plateau repository's tests, run twice — under the per-language tracer
# (Core/tracers/python_trace.py) and under the kernel observer (Core/observe/lang/python/py_calls.bt) —
# and the two traces compared edge by edge. Needs root (bpftrace), CPython 3.12 at /usr/bin/python3.12.
#
#   tools/lab/plateau_py.sh NAME ROOT_REL [TEST_ARGS...]
#     NAME       the checkout in ~/repos/NAME
#     ROOT_REL   the package directory recorded, relative to the checkout (the tracer's --root)
#     TEST_ARGS  pytest's arguments (default: tests)
# Writes ~/results/NAME.json: edges in each, in both, only in one, counts that differ, and times.
# REUSE_TRACE=1: keep an existing tracer run (the tracer is slow, and its result doesn't change).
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
sudo BPFTRACE_MAX_STRLEN=120 BPFTRACE_MAX_MAP_KEYS=2000000 bpftrace -q -f json -o "$OUT/$NAME.calls.json" "$OPTUM/Core/observe/lang/python/py_calls.bt" \
  -c "setpriv --reuid=$(id -u) --regid=$(id -g) --init-groups /usr/bin/env PYTHONPERFSUPPORT=1 HOME=$HOME ${PYTEST[*]}" > "$OUT/$NAME.obs.log" 2>&1 || true
t1=$(date +%s)
BPFTRACE_MAX_MAP_KEYS=2000000 "$VENV/bin/python" "$OPTUM/Core/observe/lang/python/py_calls_to_trace.py" "$OUT/$NAME.calls.json" --root "$ROOT" -o "$OUT/$NAME.obs.json" 2> "$OUT/$NAME.conv.log"
t2=$(date +%s)
if [[ "${REUSE_TRACE:-}" == 1 && -s "$OUT/$NAME.trace.json" ]]; then
  log "tracer: reusing the earlier run"
  t3=$((t2 + $(python3 -c "import json; print(json.load(open('$OUT/$NAME.json'))['tracer_seconds'])" 2>/dev/null || echo 0)))
else
  log "tracer"
  "$VENV/bin/python" "$OPTUM/Core/tracers/python_trace.py" --root "$ROOT" -o "$OUT/$NAME.trace.json" -m pytest -- -q -p no:cacheprovider "${ARGS[@]}" > "$OUT/$NAME.trace.log" 2>&1 || true
  t3=$(date +%s)
fi
python3 - "$OUT/$NAME.obs.json" "$OUT/$NAME.trace.json" "$NAME" $((t1 - t0)) $((t3 - t2)) "$OUT/$NAME.obs.log" "$OUT/$NAME.trace.log" > "$OUT/$NAME.json" <<'PY'
import json, re, sys
obs_f, tr_f, name, obs_s, tr_s, obs_log, tr_log = sys.argv[1:]
o = {(c["from"], c["to"]): c["count"] for c in json.load(open(obs_f))["calls"]}
t = {(c["from"], c["to"]): c["count"] for c in json.load(open(tr_f))["calls"]}
both = set(o) & set(t)
def summary(p):
    m = re.findall(r"(\d+ (?:passed|failed)[^\n]*)", open(p, errors="replace").read())
    return m[-1] if m else "?"
print(json.dumps({"repo": name, "tracer_edges": len(t), "observer_edges": len(o), "both": len(both),
                  "recall": round(100 * len(both) / len(t), 1) if t else None,
                  "only_tracer": sorted(map(list, set(t) - set(o))), "only_observer": sorted(map(list, set(o) - set(t))),
                  "count_differs": sorted([list(k) + [o[k], t[k]] for k in both if o[k] != t[k]]),
                  "observer_seconds": int(obs_s), "tracer_seconds": int(tr_s),
                  "observer_tests": summary(obs_log), "tracer_tests": summary(tr_log),
                  "observer_stats": json.load(open(obs_f)).get("stats")}, indent=1))
PY
log "done: $(python3 -c "import json; d=json.load(open('$OUT/$NAME.json')); print(d['both'], 'of', d['tracer_edges'], 'tracer edges;', len(d['only_observer']), 'only observed;', len(d['count_differs']), 'counts differ')")"
