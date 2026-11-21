#!/usr/bin/env python3
"""Stage 1 again, with Optum's *generated* services in place of the hand-written owned one (the
generator's slice G4, docs/plans/generator.md): the generated webhook marks orders paid, the
generated orders service invoices and completes them; the hand-written owned service stays as the
fallback.

    python3 testco/stages/generated.py shadow     # generated services in shadow (drafts), owned live
    python3 testco/stages/generated.py compare    # the generated webhook's drafts against what owned did
    python3 testco/stages/generated.py switch     # generated live, owned to shadow (needs approval)
    python3 testco/stages/generated.py fallback   # owned live again, generated back to shadow (no approval)
    python3 testco/stages/generated.py check      # orders, regulated, contract (generated vs the old glue)

The switch needs two approvals in testco/data/testbench-audit.jsonl. On the test company that may be
the test bench's automated approver (optum audit approve-test), accepted here only because this is a
test-bench log and the harness asks for it explicitly; a real switch needs two people.
"""
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import stage1  # noqa: E402  (its checks, endpoints, mode and optum helpers)

TESTCO = stage1.TESTCO
BENCH = os.path.join(TESTCO, "data", "testbench-audit.jsonl")
GEN_WEBHOOK = "http://generated-webhook.testco.internal:7102/stripe-events"
GEN_ORDERS = "http://generated-orders.testco.internal:7101/stripe-events"
OWNED = stage1.OWNED_HOOK


def generated_mode(mode):
    out = subprocess.run(["docker", "compose", "-f", os.path.join(TESTCO, "compose.yaml"), "up", "-d", "--no-deps",
                          "--force-recreate", "generated-orders", "generated-webhook"],
                         env={**os.environ, "GENERATED_MODE": mode}, capture_output=True, text=True)
    if out.returncode:
        sys.exit(f"generated services: {out.stderr[-300:]}")


def audit(action, **detail):
    subprocess.run([stage1.optum_binary(), "audit", "append", BENCH, "--actor", "generated stage harness", "--action", action,
                    "--subject", "stage1-generated", "--detail", json.dumps(detail)], check=True, capture_output=True)


def check_contract():
    """The generated orders service writes to accounting as the old glue did: no new write, the same
    invoice fields."""
    new_ops = stage1.accounting_spec("generated-orders")
    if not new_ops:
        return True, "the generated orders service hasn't called accounting yet"
    old_ops = stage1.accounting_spec("automation", "company")
    reads = ("search", "search_read", "search_count", "read", "fields_get", "name_search")
    extra = set(new_ops) - set(old_ops) - {"rpc res.partner.create"}
    new_reads = sorted(op for op in extra if op.rsplit(".", 1)[-1] in reads)
    extra = sorted(extra - set(new_reads))
    create = "rpc account.move.create"
    fo = set(old_ops.get(create, {}).get("request_fields", {}))
    fn = set(new_ops.get(create, {}).get("request_fields", {}))
    problems = ([f"writes the old glue never made: {extra}"] if extra else []) + (
        [f"invoice fields differ: only new {sorted(fn - fo)}, only old {sorted(fo - fn)}"] if create in new_ops and fn != fo else [])
    return not problems, "; ".join(problems) or f"the same writes and invoice fields ({len(fn)}) as the old glue" + (
        f"; new reads only: {new_reads}" if new_reads else "")


def check():
    results = {"orders": stage1.check_orders(), "regulated": stage1.check_regulated(), "contract": check_contract()}
    for name, (ok, detail) in results.items():
        print(f"{'ok  ' if ok else 'FAIL'}  {name:9} {detail}")
    return all(ok for ok, _ in results.values())


def main():
    step = sys.argv[1] if len(sys.argv) == 2 else ""
    if step == "shadow":
        generated_mode("shadow")
        stage1.set_mode("live")
        stage1.set_endpoints(GEN_WEBHOOK, OWNED, GEN_ORDERS)
        audit("shadow")
        print("shadow: owned live; the generated webhook and orders services get every event and write drafts")
    elif step == "compare":
        # The generated webhook's drafts against the owned service's own "processing" writes.
        drafts = subprocess.run(["docker", "compose", "-f", os.path.join(TESTCO, "compose.yaml"), "exec", "-T", "owned-db",
                                 "psql", "-U", "owned", "-d", "gen_webhook", "-At", "-c",
                                 "select case_id, payload from generated_drafts"], capture_output=True, text=True).stdout
        gen = {c: json.loads(p) for c, p in (line.split("|", 1) for line in drafts.splitlines() if "|" in line)}
        owned = {}
        for line in open(os.path.join(TESTCO, "recordings", "shop.jsonl")):
            r = json.loads(line)
            b = r["request"]["body"]
            if r.get("client") == "owned" and r["method"] == "PUT" and isinstance(b, dict) and b.get("status") == "processing":
                owned[r["path"].rsplit("/", 1)[1]] = b
        both = [c for c in gen if c in owned]
        same = sum(gen[c] == owned[c] for c in both)
        print(f"compare: the generated webhook's draft equals what the owned service did in {same} of {len(both)} orders")
        sys.exit(0 if both and same == len(both) else 1)
    elif step == "switch":
        if not check():
            sys.exit("not switching: a check fails before the switch")
        out = subprocess.run([stage1.optum_binary(), "audit", "use-approval", BENCH, "--stage", "stage1-generated", "--step",
                              "switch", "--approvers", "2", "--actor", "generated stage harness", "--test-bench"],
                             capture_output=True, text=True)
        if out.returncode:
            sys.exit(f"not switching: {(out.stderr or out.stdout).strip()}")
        print(out.stdout.strip())
        generated_mode("live")
        stage1.set_mode("shadow")
        stage1.set_endpoints(GEN_WEBHOOK, GEN_ORDERS, OWNED)
        audit("switch")
        print("switch: the generated services are live; the hand-written owned service is the fallback, in shadow")
    elif step == "fallback":
        stage1.set_mode("live")
        stage1.set_endpoints(GEN_WEBHOOK, OWNED, GEN_ORDERS)
        generated_mode("shadow")
        audit("fallback", note="no approval needed: getting back to safety never waits")
        print("fallback: the owned service is live again; the generated services are back in shadow")
    elif step == "check":
        sys.exit(0 if check() else 1)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
