#!/usr/bin/env python3
"""Compare warmed SQGI, Node, GJS, Python and optional C++ workloads."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import shutil
import statistics
import subprocess
import sys
from benchmark_kernels import (APPLICATION_COUNT, FLOAT_KERNELS, MANIFEST, PERSISTENT_MANIFEST,
                               add_kernel_set,
                               persistent_cases, select_kernels, summarize_ratios)
from run_sqgi_node_benchmarks import parse, positive


def cache_settings(binary):
    path = binary.parent / 'CMakeCache.txt'
    wanted = {'CMAKE_BUILD_TYPE', 'CMAKE_CXX_COMPILER', 'CMAKE_CXX_FLAGS',
              'CMAKE_CXX_FLAGS_RELEASE', 'CMAKE_CXX_FLAGS_RELWITHDEBINFO',
              'SQ_ENABLE_JIT', 'SQGI_BYTECODE_JIT_BACKEND',
              'SQGI_THREADED_DISPATCH',
              'SQGI_ENABLE_LTO', 'SQGI_PGO_MODE', 'SQGI_PGO_DIRECTORY', 'SQGI_ENABLE_ASAN'}
    result = {}
    if path.exists():
        for line in path.read_text().splitlines():
            if ':' in line and '=' in line:
                key, value = line.split('=', 1)
                key = key.split(':', 1)[0]
                if key in wanted:
                    result[key] = value
    return result


def profile_identity(build):
    if build.get('SQGI_PGO_MODE') != 'USE':
        return None
    directory = Path(build['SQGI_PGO_DIRECTORY'])
    profiles = sorted(directory.rglob('*.gcda'))
    digest = hashlib.sha256()
    for profile in profiles:
        digest.update(str(profile.relative_to(directory)).encode() + b'\0')
        digest.update(hashlib.sha256(profile.read_bytes()).digest())
    return dict(files=len(profiles), sha256=digest.hexdigest())


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sqgi', type=Path, required=True)
    parser.add_argument('--sqgi-llvm', type=Path, help='also compare SQGI with the deprecated LLVM bytecode JIT')
    parser.add_argument('--sqgi-pgo', type=Path, help='also show a separately trained SQGI build')
    parser.add_argument('--sqgi-baseline', type=Path, help='also compare an earlier build with matching options')
    parser.add_argument('--suite', choices=['kernels', 'persistent', 'applications', 'roots'], default='kernels')
    parser.add_argument('--case', help='run a single kernel from benchmarks/manifest.json')
    parser.add_argument('--seed', type=positive, default=17, help='input seed for the applications suite')
    parser.add_argument('--node', default=shutil.which('node') or 'node')
    parser.add_argument('--gjs', default=shutil.which('gjs') or 'gjs')
    parser.add_argument('--gjs-mode', choices=['module', 'script'], default='module')
    parser.add_argument('--python', default=sys.executable)
    parser.add_argument('--cpp', type=Path,
                        help='optional sqgi_bench_cpp_kernels binary (kernels suite only)')
    parser.add_argument('--runs', type=positive, default=5)
    parser.add_argument('--iterations', type=positive, default=80000)
    parser.add_argument('--warmups', type=positive, default=5)
    parser.add_argument('--threshold', type=positive, default=None)
    parser.add_argument('--jit', type=int, choices=[0, 1], default=1,
                        help='enable JIT or measure the interpreter in all SQGI builds')
    parser.add_argument('--cpu', type=int)
    parser.add_argument('--output', type=Path, required=True)
    add_kernel_set(parser)
    args = parser.parse_args()
    cases = select_kernels(parser, args)
    expected_cases = cases
    if args.cpp and args.suite != 'kernels':
        parser.error('--cpp currently supports only --suite kernels')
    binaries = {'sqgi': args.sqgi.resolve()}
    if args.sqgi_llvm:
        binaries['sqgi_llvm'] = args.sqgi_llvm.resolve()
    if args.sqgi_pgo:
        binaries['sqgi_pgo'] = args.sqgi_pgo.resolve()
    if args.sqgi_baseline:
        binaries['sqgi_baseline'] = args.sqgi_baseline.resolve()
    if args.threshold is None:
        args.threshold = 1000 if args.suite == 'persistent' else 1
    if args.suite == 'kernels':
        sq_script = root / 'benchmarks/harnesses/sqgi_runner.nut'
        js_path = root / 'benchmarks/harnesses/js_runner.js'
        py_path = root / 'benchmarks/harnesses/python_runner.py'
        expected_count = len(cases)
        float_kernels = FLOAT_KERNELS
    elif args.suite == 'persistent':
        sq_script = root / 'benchmarks/persistent/harnesses/sqgi_persistent_runner.nut'
        js_path = root / 'benchmarks/persistent/harnesses/js_persistent_runner.js'
        py_path = root / 'benchmarks/persistent/harnesses/python_persistent_runner.py'
        expected_cases = persistent_cases()
        expected_count = len(expected_cases)
        float_kernels = {k for k, c in expected_cases.items() if c['is_float']}
    else:
        sq_name, port_name, expected_count, float_kernels = {
            'applications': ('bench_application_workloads.nut', 'application_workloads', APPLICATION_COUNT, {'filter_stream'}),
            'roots': ('bench_root_workloads.nut', 'root_workloads', 4, set()),
        }[args.suite]
        sq_script = root / 'test' / sq_name
        js_path = root / 'demo/benchmarks' / f'node_{port_name}.js'
        py_path = root / 'demo/benchmarks' / f'python_{port_name}.py'
    envs, commands, runtime_metadata = {}, {}, {}
    for name, binary in binaries.items():
        env = dict(os.environ, SQGI_JIT=str(args.jit),
                   SQGI_JIT_THRESHOLD=str(args.threshold), SQGI_JIT_TRACE='0')
        env['LD_LIBRARY_PATH'] = str(binary.parent) + (':' + env['LD_LIBRARY_PATH'] if env.get('LD_LIBRARY_PATH') else '')
        widths = subprocess.check_output([str(binary), '-e', 'print(_intsize_ + " " + _floatsize_)'], env=env, text=True).split()
        if widths != ['8', '8']:
            parser.error(f'{name} must use int64 and double')
        envs[name] = env
        commands[name] = [str(binary), str(sq_script), '--bench',
                          f'--iterations={args.iterations}', f'--warmups={args.warmups}',
                          f'--seed={args.seed}']
        runtime_metadata[name] = dict(binary=str(binary), sha256=hashlib.sha256(binary.read_bytes()).hexdigest(),
                                      integer_bytes=8, float_bytes=8, build=cache_settings(binary))
        runtime_metadata[name]['profile_identity'] = profile_identity(runtime_metadata[name]['build'])
    for name, binary, script_path in [('node', args.node, js_path),
                                      ('gjs', args.gjs, js_path),
                                      ('python', args.python, py_path)]:
        resolved = shutil.which(binary)
        if not resolved:
            parser.error(f'{name} executable unavailable: {binary}')
        runtime_metadata[name] = dict(binary=resolved, version=subprocess.check_output([resolved, '--version'], text=True).strip())
        envs[name] = os.environ.copy()
        mode = ['-m'] if name == 'gjs' and args.gjs_mode == 'module' else []
        if name == 'gjs':
            runtime_metadata[name]['mode'] = args.gjs_mode
        commands[name] = [resolved, *mode, str(script_path),
                          str(args.iterations), str(args.warmups), str(args.seed)]
    sources = [sq_script, js_path, py_path]
    if args.cpp:
        binary = args.cpp.resolve()
        details = dict(line.split('\t', 1) for line in subprocess.check_output(
            [str(binary), '--metadata'], text=True).splitlines())
        if details.get('integer_bytes') != '8' or details.get('float_bytes') != '8':
            parser.error('C++ comparison requires int64 and double')
        runtime_metadata['cpp'] = dict(binary=str(binary),
            sha256=hashlib.sha256(binary.read_bytes()).hexdigest(),
            compiler=details['compiler'], target_flags=details['flags'],
            build=cache_settings(binary), integer_bytes=8, float_bytes=8,
            representation='typed fixed fields/arrays; unordered_map string keys; growing vector')
        envs['cpp'] = os.environ.copy()
        commands['cpp'] = [str(binary), str(args.iterations), str(args.warmups)]
        sources.extend([root / 'benchmarks/harnesses/cpp_runner.cpp',
                        root / 'tools/generate_benchmark_registry.py', root / 'tools/benchmark_kernels.py'])
    if cases:
        for command in commands.values():
            command.append(f'--kernel-set={args.kernel_set}')
            if args.case:
                command.append(f'--case={args.case}')
    if expected_cases:
        manifest = MANIFEST if cases else PERSISTENT_MANIFEST
        sources.extend([manifest, root / 'benchmarks/harnesses/load_cases.nut'])
        for name, case in expected_cases.items():
            for ext in ('nut', 'js', 'py', 'hpp'):
                if ext != 'hpp' or args.cpp:
                    sources.append(manifest.parent / 'cases' / name / f'{name}.{ext}')
            if 'shared_model' in case:
                model = case['shared_model']
                for ext in ('nut', 'js'):
                    sources.append(MANIFEST.parent / 'cases' / model / f'{model}.{ext}')
    names = list(commands)
    prefix = ['taskset', '-c', str(args.cpu)] if args.cpu is not None else []
    metadata = dict(runtimes=runtime_metadata, platform=platform.platform(), runs=args.runs,
                    iterations=args.iterations, warmups=args.warmups, threshold=args.threshold, jit=args.jit,
                    cpu=args.cpu, suite=args.suite, seed=args.seed,
                    started_utc=datetime.now(timezone.utc).isoformat(),
                    load_average_start=os.getloadavg() if hasattr(os, 'getloadavg') else None,
                    source_hashes={str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest()
                                   for p in sources},
                    order='rotating runtime order, one fresh process per runtime per round')
    if cases:
        metadata['kernel_set'] = args.kernel_set
        if args.case:
            metadata['case'] = args.case
    if args.cpu is not None:
        cpufreq = Path(f'/sys/devices/system/cpu/cpu{args.cpu}/cpufreq')
        metadata['cpu_frequency'] = {key: (cpufreq / key).read_text().strip()
                                     for key in ('cpuinfo_max_freq', 'scaling_governor')
                                     if (cpufreq / key).exists()}
    if Path('/proc/cpuinfo').exists():
        metadata['cpu_model'] = next((line.split(':', 1)[1].strip() for line in Path('/proc/cpuinfo').read_text().splitlines()
                                      if line.startswith('model name')), 'unknown')
    samples, raw = {}, []
    # Establish semantics independently of all native compilers before timing.
    reference_command = [arg if not arg.startswith('--warmups=') else '--warmups=0'
                         for arg in commands['sqgi']]
    reference_proc = subprocess.run(prefix + reference_command, cwd=root,
        env=dict(envs['sqgi'], SQGI_JIT='0'), text=True, capture_output=True, check=True, timeout=300)
    reference = parse(reference_proc.stdout, expected_count, float_kernels)
    if expected_cases and (reference.keys() != expected_cases.keys() or any(
            reference[k]['iterations'] != args.iterations * c['scale'] for k, c in expected_cases.items())):
        raise ValueError('interpreter results differ from the manifest selection')
    raw.append(dict(runtime='interpreter_reference', command=reference_command,
                    stdout=reference_proc.stdout, stderr=reference_proc.stderr))
    for run in range(args.runs):
        order = names[run % len(names):] + names[:run % len(names)]
        for name in order:
            proc = subprocess.run(prefix + commands[name], cwd=root, env=envs[name], text=True,
                                  capture_output=True, check=True, timeout=300)
            rows = parse(proc.stdout, expected_count, float_kernels)
            if rows.keys() != reference.keys():
                raise ValueError(f'{name}: kernel names differ')
            for kernel, row in rows.items():
                expected = reference[kernel]
                equal = (math.isfinite(row['checksum']) and
                         math.isclose(row['checksum'], expected['checksum'], rel_tol=1e-10, abs_tol=1e-10)
                         if kernel in float_kernels else row['checksum'] == expected['checksum'])
                if row['iterations'] != expected['iterations'] or not equal:
                    raise ValueError(f'{name}/{kernel}: checksum or iteration mismatch: {row} vs {expected}')
                if not math.isfinite(row['us']) or row['us'] <= 0:
                    raise ValueError(f'{name}/{kernel}: invalid timing; increase iterations')
                samples.setdefault(kernel, {runtime: [] for runtime in names})[name].append(row['us'])
            raw.append(dict(round=run + 1, runtime=name, command=commands[name], stdout=proc.stdout, stderr=proc.stderr))
            print(f'Round {run + 1}/{args.runs}: {name}; all {expected_count} checksums match', file=sys.stderr, flush=True)
        # Preserve completed rounds if a later runtime fails or is interrupted.
        args.output.write_text(json.dumps(dict(metadata=metadata, completed_rounds=run + 1, samples=samples, raw=raw), indent=2) + '\n')
    medians = {kernel: {name: statistics.median(values) for name, values in row.items()} for kernel, row in samples.items()}
    spread = {kernel: {name: dict(min=min(values), max=max(values),
                                relative_range=(max(values) - min(values)) / statistics.median(values))
                       for name, values in row.items()} for kernel, row in samples.items()}
    ratios = {kernel: {name: row['sqgi'] / row[name] for name in names if name != 'sqgi'} for kernel, row in medians.items()}
    print('Microseconds per iteration; lower is faster')
    print('kernel\t' + '\t'.join(names))
    for kernel, row in medians.items():
        print(kernel + '\t' + '\t'.join(f'{row[name]:.9f}' for name in names))
    summary = {}
    if cases:
        for name in names:
            if name == 'sqgi':
                continue
            summary[name] = summarize_ratios(cases, {k: row[name] for k, row in ratios.items()})
            for group, row in summary[name].items():
                print(f"{group}: SQGI/{name} geometric mean {row['geometric_mean']:.3f}x, "
                      f"SQGI wins {row['wins']}/{row['count']}, ties {row['ties']}")
    metadata['finished_utc'] = datetime.now(timezone.utc).isoformat()
    metadata['load_average_end'] = os.getloadavg() if hasattr(os, 'getloadavg') else None
    args.output.write_text(json.dumps(dict(metadata=metadata, completed_rounds=args.runs, medians=medians,
        sqgi_over_other_time=ratios, summary=summary, spread=spread, samples=samples, raw=raw), indent=2) + '\n')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
