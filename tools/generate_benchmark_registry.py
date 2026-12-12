"""Build the optional C++ baseline's include list and dispatch table."""
from pathlib import Path
import sys

from benchmark_kernels import CASES, SET_GROUPS


def generate():
    lines = ['// Generated from benchmarks/manifest.json.']
    for case in CASES:
        name = case['name']
        lines.append(f'#include "cases/{name}/{name}.hpp"')
    lines.append('static const BenchmarkCase benchmarks[] = {')
    for case in CASES:
        name = case['name']
        function = case.get('cpp', name)
        handlers = f'nullptr, {function}' if case['float'] else f'{function}, nullptr'
        groups = ', '.join(f'"{key}"' for key, groups in SET_GROUPS.items()
                           if case.get('group', 'core') in groups)
        values = ', '.join(str(case[k]) for k in ('scale', 'check_n', 'expected', 'epsilon'))
        lines.append(f'    {{"{name}", {handlers}, {values}, {{{groups}}}}},')
    lines.append('};')
    return '\n'.join(lines) + '\n'


if __name__ == '__main__':
    Path(sys.argv[1]).write_text(generate(), encoding='utf-8')
