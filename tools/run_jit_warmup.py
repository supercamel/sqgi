#!/usr/bin/env python3
"""Compare fresh SQGI processes, with independent compiler-only timing runs."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
from statistics import median
import subprocess
from time import perf_counter_ns

from benchmark_kernels import MANIFEST, add_kernel_set, select_kernels
from run_execution_benchmarks import host_snapshot, positive


ROOT = Path(__file__).resolve().parents[1]
HARNESS = ROOT / 'benchmarks/harnesses/sqgi_warmup.nut'
TIMING = re.compile(r'^\[sqjit:stats\] compile_ns proto=(\d+) loop=(\d+) '
                    r'proto_attempts=(\d+) loop_attempts=(\d+) checked=(\d+) checked_attempts=(\d+)$', re.MULTILINE)


def measure(args, binary, expected, passes, trace=False, jit=True):
    cmd = ['taskset', '-c', str(args.cpu)] if args.cpu is not None else []
    cmd += [str(binary), str(HARNESS), str(args.iterations), str(passes), args.case or '*', args.kernel_set]
    env = dict(os.environ, SQGI_JIT=str(int(jit)), SQGI_JIT_THRESHOLD=str(args.threshold),
               SQGI_JIT_TRACE='compile' if trace else '0')
    env['LD_LIBRARY_PATH'] = os.pathsep.join([str(binary.parent)] +
                                             ([env['LD_LIBRARY_PATH']] if env.get('LD_LIBRARY_PATH') else []))
    host = host_snapshot(args.cpu)
    start = perf_counter_ns()
    proc = subprocess.run(cmd, cwd=ROOT, env=env, capture_output=True, text=True,
                          check=True, timeout=300)
    elapsed = perf_counter_ns() - start
    calls = [dict() for _ in range(passes)]
    checksums = {}
    for line in proc.stdout.splitlines():
        if not line.startswith('CALL\t'):
            continue
        _, index, name, count, us, value = line.split('\t')
        index = int(index)
        if not 0 <= index < passes or name in calls[index] or expected.get(name) != int(count):
            raise ValueError(f'invalid or duplicate measurement: {line}')
        if checksums.setdefault(name, value) != value or int(us) < 0:
            raise ValueError(f'inconsistent measurement: {line}')
        calls[index][name] = int(us)
    if any(list(row) != list(expected) for row in calls):
        raise ValueError(f'incomplete or reordered suite: {proc.stderr[-500:]}')
    result = {'process_ns': elapsed, 'host': host}
    if trace:
        samples = TIMING.findall(proc.stdout)
        if len(samples) != 1:
            raise ValueError('expected one compile timing report, check SQGI_JIT_TRACE=compile support')
        proto, loop, nproto, nloop, checked, nchecked = map(int, samples[0])
        result.update(proto_ns=proto, loop_ns=loop, checked_ns=checked, total_ns=proto + loop + checked,
                      proto_attempts=nproto, loop_attempts=nloop, checked_attempts=nchecked)
    else:
        result.update(calls_us=calls, pass_us=[sum(row.values()) for row in calls])
    return result, checksums


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    handwritten = parser.add_mutually_exclusive_group(required=True)
    handwritten.add_argument('--x64', type=Path, help='SQGI with the handwritten x86-64 backend')
    handwritten.add_argument('--aarch64', type=Path, help='SQGI with the handwritten AArch64 backend')
    parser.add_argument('--llvm', type=Path, help='also compare the deprecated LLVM JIT')
    parser.add_argument('--iterations', type=positive, default=8000)
    parser.add_argument('--passes', type=positive, default=6)
    parser.add_argument('--runs', type=positive, default=5)
    parser.add_argument('--threshold', type=positive, default=1000)
    parser.add_argument('--case', help='isolate one kernel per process')
    parser.add_argument('--cpu', type=int)
    parser.add_argument('--output', type=Path, required=True)
    add_kernel_set(parser)
    args = parser.parse_args()
    cases = select_kernels(parser, args)
    expected = {name: c['scale'] * args.iterations for name, c in cases.items()}
    arch = 'aarch64' if args.aarch64 else 'x64'
    binaries = {arch: (args.aarch64 or args.x64).resolve()}
    if args.llvm:
        binaries['llvm'] = args.llvm.resolve()
    _, reference = measure(args, binaries[arch], expected, 1, jit=False)
    profiles = {'latency': (args.passes, False), 'compile_first': (1, True)}
    if args.passes > 1:
        profiles['compile_all'] = (args.passes, True)
    samples = {name: {key: [] for key in profiles} for name in binaries}
    for profile, (passes, trace) in profiles.items():
        for i in range(args.runs):
            for name in (list(binaries) if i % 2 == 0 else list(reversed(binaries))):
                data, values = measure(args, binaries[name], expected, passes, trace)
                if values != reference:
                    raise ValueError(f'{name} differs from interpreter on '
                                     f'{[k for k in reference if values[k] != reference[k]]}')
                samples[name][profile].append(data)
            print(f'{profile} run {i+1}/{args.runs}', flush=True)
    summary = {}
    for name, rows in samples.items():
        times = rows['latency']
        summary[name] = {
            'pass_ms': [median(s['pass_us'][i] for s in times) / 1000 for i in range(args.passes)],
            'all_calls_ms': median(sum(s['pass_us']) for s in times) / 1000,
            'process_ms': median(s['process_ns'] for s in times) / 1e6,
            **{key + '_ms': median(s['total_ns'] for s in rows[key]) / 1e6
               for key in profiles if key != 'latency'}}
    print(json.dumps(summary, indent=2))
    hashes = {k: hashlib.sha256(p.read_bytes()).hexdigest()
              for k, p in dict(binaries, harness=HARNESS, loader=HARNESS.with_name('load_cases.nut'),
                               manifest=MANIFEST, driver=Path(__file__)).items()}
    options = {k: v for k, v in vars(args).items() if k not in ('x64', 'aarch64', 'llvm', 'output')}
    report = dict(options=options, sha256=hashes, counts=expected, checksums=reference,
                  medians=summary, samples=samples)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n')


if __name__ == '__main__':
    main()
