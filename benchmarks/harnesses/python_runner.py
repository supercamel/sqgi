#!/usr/bin/env python3
"""Consolidated Python benchmark harness.

Loads individual benchmark sources from benchmarks/cases/<name>/<name>.py
according to benchmarks/manifest.json.
"""
import importlib.util
import json
import math
from pathlib import Path
import sys
import time


def load_kernel(path, name):
    spec = importlib.util.spec_from_file_location(f'sqgi_bench_{name}', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return getattr(module, f'{name}_kernel')


def main():
    bench_root = Path(__file__).resolve().parent.parent
    manifest = json.loads((bench_root / 'manifest.json').read_text(encoding='utf-8'))
    only_case = ''
    kernel_set = 'all'
    positional = []
    for arg in sys.argv[1:]:
        if arg.startswith('--case='):
            only_case = arg[len('--case='):]
        elif arg.startswith('--kernel-set='):
            kernel_set = arg[len('--kernel-set='):]
        else:
            positional.append(arg)
    iterations = int(positional[0]) if len(positional) > 0 else 80000
    warmups = int(positional[1]) if len(positional) > 1 else 5
    if iterations <= 0 or warmups < 0:
        raise ValueError('iterations must be positive and warmups nonnegative')

    groups = manifest['sets'].get(kernel_set, [kernel_set])
    selected = [c for c in manifest['cases']
                if (kernel_set == 'all' or c.get('group', 'core') in groups)
                and (not only_case or c['name'] == only_case)]
    if not selected:
        raise ValueError(f'no matching benchmark in {kernel_set}: {only_case}')

    cases = []
    for c in selected:
        name = c['name']
        fn = load_kernel(bench_root / 'cases' / name / f'{name}.py', name)
        actual = fn(c['check_n'])
        if not math.isfinite(actual) or abs(actual - c['expected']) > c['epsilon']:
            raise ValueError(f'{name}: {actual} expected {c["expected"]}')
        cases.append((c, fn))

    sink = 0
    for c, fn in cases:
        n = iterations * c['scale']
        for _ in range(warmups):
            sink += fn(n)
        start = time.perf_counter_ns()
        checksum = fn(n)
        elapsed = time.perf_counter_ns() - start
        print(f'BENCH\t{c["name"]}\t{n}\t{elapsed / 1000 / n:.9f}\t{checksum}')
    print(f'SINK\t{sink}')


if __name__ == '__main__':
    main()
