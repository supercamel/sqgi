"""Shared manifest selection and equal-weight summaries for the kernel drivers."""
import json
from pathlib import Path
from statistics import geometric_mean, median


APPLICATION_COUNT = 29
MANIFEST = Path(__file__).resolve().parents[1] / 'benchmarks/manifest.json'
PERSISTENT_MANIFEST = MANIFEST.parent / 'persistent/manifest.json'
DATA = json.loads(MANIFEST.read_text(encoding='utf-8'))
CASES = DATA['cases']
FLOAT_KERNELS = {c['name'] for c in CASES if c['float']}
GROUPS = tuple(dict.fromkeys(c.get('group', 'core') for c in CASES))
SET_GROUPS = {'all': GROUPS, **{key: (key,) for key in GROUPS}, **DATA['sets']}


def persistent_cases():
    data = json.loads(PERSISTENT_MANIFEST.read_text(encoding='utf-8'))
    return {entry['name']: entry for entry in data['cases']}


def add_kernel_set(parser):
    parser.add_argument('--kernel-set', choices=SET_GROUPS, default='all',
                        help='select a workload group or replay the classic 92 kernels')


def select_kernels(parser, args):
    """Return the selected manifest entries in execution order."""
    if getattr(args, 'suite', 'kernels') != 'kernels':
        if args.kernel_set != 'all' or getattr(args, 'case', None) is not None:
            parser.error('--kernel-set and --case require --suite kernels')
        return {}
    selected = {}
    for case in CASES:
        name = case['name']
        if case.get('group', 'core') not in SET_GROUPS[args.kernel_set]:
            continue
        if getattr(args, 'case', None) is None or args.case == name:
            selected[name] = case
    if not selected:
        parser.error(f'no matching kernel in {args.kernel_set!r}, see benchmarks/manifest.json')
    return selected


def summarize_ratios(cases, ratios):
    """Ratios are candidate time / reference time, using per-kernel medians."""
    if cases.keys() != ratios.keys():
        raise ValueError('kernel names differ from the manifest selection')
    result = {}
    for group in ('all', *GROUPS):
        values = [ratios[name] for name, case in cases.items()
                  if group == 'all' or case.get('group', 'core') == group]
        if not values or (group == 'all' and len({c.get('group', 'core') for c in cases.values()}) == 1):
            continue
        result[group] = dict(count=len(values), geometric_mean=geometric_mean(values),
                             median=median(values), wins=sum(v < 1 for v in values),
                             ties=sum(v == 1 for v in values))
    return result
