#!/usr/bin/env python3
"""Run a script under the process name "optumscenario", the name the eBPF probes are scoped to.

    python3 testco/observe/ebpf/run_named.py testco/saas/stripe_scenario_b.py
"""
import ctypes
import runpy
import sys

ctypes.CDLL(None).prctl(15, b"optumscenario", 0, 0, 0)  # PR_SET_NAME: the kernel's name for this process
sys.argv = sys.argv[1:]
runpy.run_path(sys.argv[0], run_name="__main__")
