#!/usr/bin/env python3
"""Persistent-state / escaping-object Python benchmark harness."""
import importlib.util
import json
from pathlib import Path
import sys
import time

BENCH_ROOT = Path(__file__).resolve().parent.parent
MANIFEST = json.loads((BENCH_ROOT / "manifest.json").read_text())

args = sys.argv[1:]
only_case = ""
skip_check = False
pos = []
for a in args:
    if a.startswith("--case="):
        only_case = a.split("=", 1)[1]
    elif a == "--no-check":
        skip_check = True
    else:
        pos.append(a)

iterations = int(pos[0]) if len(pos) > 0 else 20000
warmups = int(pos[1]) if len(pos) > 1 else 5

selected = [c for c in MANIFEST["cases"] if not only_case or c["name"] == only_case]
if not selected:
    raise SystemExit(f"unknown persistent benchmark case: {only_case}")

mods = {}
for c in selected:
    path = BENCH_ROOT / "cases" / c["name"] / f"{c['name']}.py"
    spec = importlib.util.spec_from_file_location(c["name"], path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    mods[c["name"]] = mod

def run_int(state, step_fn, n):
    total = 0
    for i in range(n):
        total = (total + step_fn(state, i)) & 0x3fffffff
    return total

def run_float(state, step_fn, n):
    total = 0.0
    for i in range(n):
        total = total + step_fn(state, i)
    return total

if not skip_check:
    for k in selected:
        m = mods[k["name"]]
        st = getattr(m, f"{k['name']}_setup")()
        step = getattr(m, f"{k['name']}_step")
        actual = run_float(st, step, k["check_n"]) if k["is_float"] else run_int(st, step, k["check_n"])
        if abs(actual - k["expected"]) > k["epsilon"]:
            raise SystemExit(f"{k['name']}: {actual} expected {k['expected']}")

sink = 0.0
for k in selected:
    m = mods[k["name"]]
    setup = getattr(m, f"{k['name']}_setup")
    step = getattr(m, f"{k['name']}_step")
    n = iterations * k["scale"]
    for _ in range(warmups):
        ws = setup()
        sink += run_float(ws, step, n) if k["is_float"] else run_int(ws, step, n)
    st = setup()
    t0 = time.perf_counter_ns()
    checksum = run_float(st, step, n) if k["is_float"] else run_int(st, step, n)
    dt_us = (time.perf_counter_ns() - t0) / 1000.0
    print(f"BENCH\t{k['name']}\t{n}\t{dt_us / n:.9f}\t{checksum}")
print(f"SINK\t{sink}")
