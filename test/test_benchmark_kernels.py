"""Check kernel selection and cross-language results outside the manifest fixtures."""
import argparse
import math
import os
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
SQGI = [os.environ['SQGI_BIN']] if os.environ.get('SQGI_BIN') else []
sys.path.insert(0, str(ROOT / 'tools'))
from benchmark_kernels import (APPLICATION_COUNT, CASES, FLOAT_KERNELS, persistent_cases,
                               select_kernels, summarize_ratios)
from run_sqgi_node_benchmarks import parse


class BenchmarkKernels(unittest.TestCase):
    def selection(self, group, name=None):
        args = argparse.Namespace(kernel_set=group, case=name)
        return select_kernels(argparse.ArgumentParser(), args)

    def test_manifest(self):
        core = self.selection('core')
        extended = self.selection('extended')
        all_cases = self.selection('all')
        self.assertEqual(len(core), 76)
        classic = self.selection('classic')
        steps = self.selection('steps')
        records = self.selection('records')
        indexed = self.selection('indexed')
        trees = self.selection('trees')
        graphs = self.selection('graphs')
        pools = self.selection('pools')
        keys = self.selection('keys')
        cycles = self.selection('cycles')
        ranges = self.selection('ranges')
        scalar = self.selection('scalar')
        self.assertEqual(len(classic), 92)
        self.assertEqual(list(classic), list(core) + list(extended))
        self.assertEqual(len(all_cases), len(CASES))
        self.assertEqual(list(self.selection('prior')), list(classic) + list(steps))
        self.assertEqual(list(self.selection('records104')), list(classic) + list(steps) + list(records))
        self.assertEqual(list(self.selection('indexed106')), list(self.selection('records104')) + list(indexed))
        self.assertEqual(list(self.selection('trees108')), list(self.selection('indexed106')) + list(trees))
        self.assertEqual(list(self.selection('graphs110')), list(self.selection('trees108')) + list(graphs))
        self.assertEqual(list(self.selection('pools112')), list(self.selection('graphs110')) + list(pools))
        self.assertEqual(list(self.selection('keys114')), list(self.selection('pools112')) + list(keys))
        self.assertEqual(list(self.selection('cycles116')), list(self.selection('keys114')) + list(cycles))
        self.assertEqual(list(self.selection('ranges118')), list(self.selection('cycles116')) + list(ranges))
        self.assertEqual(list(self.selection('scalar120')), list(self.selection('ranges118')) + list(scalar))
        self.assertEqual(list(self.selection('updates122')), list(self.selection('scalar120')) + list(self.selection('updates')))
        self.assertEqual(list(self.selection('buffers124')), list(self.selection('updates122')) + list(self.selection('buffers')))
        self.assertEqual(list(self.selection('handoffs126')), list(self.selection('buffers124')) + list(self.selection('handoffs')))
        self.assertEqual(list(self.selection('temporaries128')), list(self.selection('handoffs126')) + list(self.selection('temporaries')))
        self.assertEqual(list(self.selection('captures130')), list(self.selection('temporaries128')) + list(self.selection('captures')))
        self.assertEqual(list(self.selection('links132')), list(self.selection('captures130')) + list(self.selection('links')))
        thresholds = self.selection('thresholds134')
        self.assertEqual(len(thresholds), 134)
        self.assertEqual(list(thresholds), list(self.selection('links132')) + list(self.selection('thresholds')))
        filters = self.selection('filters136')
        self.assertEqual(list(filters), list(thresholds) + list(self.selection('filters')))
        calls = self.selection('calls138')
        self.assertEqual(list(calls), list(filters) + list(self.selection('calls')))
        maps = self.selection('maps140')
        self.assertEqual(len(maps), 140)
        self.assertEqual(list(maps), list(calls) + list(self.selection('maps')))
        traces = self.selection('traces142')
        self.assertEqual(len(traces), 142)
        self.assertEqual(list(traces), list(maps) + list(self.selection('traces')))
        columns = self.selection('columns144')
        self.assertEqual(len(columns), 144)
        self.assertEqual(list(columns), list(traces) + list(self.selection('columns')))
        self.assertEqual(len(all_cases), 148)
        self.assertEqual(list(all_cases), list(columns) + list(self.selection('protocol')))
        methods = [c['trace_method'] for c in steps.values() if c['trace_method'] is not None]
        self.assertEqual(len(set(methods)), len(methods))
        self.assertEqual(list(self.selection('steps', 'brush_history')), ['brush_history'])
        for name in all_cases:
            for ext in ('nut', 'js', 'py', 'hpp'):
                path = ROOT / 'benchmarks/cases' / name / f'{name}.{ext}'
                self.assertTrue(path.is_file(), str(path))

    def test_equal_weight(self):
        cases = {'a': {}, 'b': {}, 'c': {'group': 'extended'}}
        summary = summarize_ratios(cases, {'a': 0.25, 'b': 1, 'c': 4})
        self.assertAlmostEqual(summary['all']['geometric_mean'], 1)
        self.assertAlmostEqual(summary['core']['geometric_mean'], 0.5)
        self.assertEqual(summary['all']['wins'], 1)
        self.assertEqual(summary['all']['ties'], 1)
        self.assertEqual(summary['extended']['median'], 4)

    def test_extended(self):
        self.compare('extended')

    def test_steps(self):
        self.compare('steps')

    def test_persistent(self):
        self.compare('persistent')

    def test_records(self):
        self.compare('records')

    def test_indexed(self):
        self.compare('indexed')

    def test_trees(self):
        self.compare('trees')

    def test_graphs(self):
        self.compare('graphs')

    def test_pools(self):
        self.compare('pools')

    def test_keys(self):
        self.compare('keys')

    def test_cycles(self):
        self.compare('cycles')

    def test_ranges(self):
        self.compare('ranges')

    def test_scalar(self):
        self.compare('scalar')

    def test_updates(self):
        self.compare('updates')

    def test_buffers(self):
        self.compare('buffers')

    def test_handoffs(self):
        self.compare('handoffs')

    def test_temporaries(self):
        self.compare('temporaries')

    def test_captures(self):
        self.compare('captures')

    def test_links(self):
        self.compare('links')

    def test_thresholds(self):
        self.compare('thresholds')

    def test_filters(self):
        self.compare('filters')

    def test_calls(self):
        self.compare('calls')

    def test_traces(self):
        self.compare('traces')

    def test_gio_workloads(self):
        if not SQGI:
            self.skipTest('run through CTest or set SQGI_BIN to exercise GIO')
        for jit, iterations in [('0', 4096), ('1', 4099)]:
            output = subprocess.check_output(
                [*SQGI, 'test/bench_gio.nut', f'--iterations={iterations}'], cwd=ROOT,
                env=dict(os.environ, SQGI_JIT=jit, SQGI_JIT_THRESHOLD='1',
                         G_DEBUG='fatal-warnings'), text=True, timeout=15)
            rows = parse(output, 3, set())
            self.assertEqual(set(rows), {'socket_lookup', 'socket_retained', 'bytes_snapshot'})
            for name in ('socket_lookup', 'socket_retained'):
                self.assertEqual(rows[name]['checksum'], iterations - iterations % 2)
            expected = 4 * ((iterations + 1) // 2) + 60 * (iterations // 2)
            self.assertEqual(rows['bytes_snapshot']['checksum'], expected)

    def test_application_callbacks(self):
        backend = os.environ.get('SQGI_TEST_JIT_BACKEND')
        if not SQGI or backend not in ('x64', 'aarch64'):
            self.skipTest('requires a handwritten JIT backend')
        # The array dispatch supplies an unused receiver. Text callbacks
        # should compile without displacing the specialized record loop.
        cmd = [*SQGI, 'test/bench_application_workloads.nut', '--iterations=4099',
               '--warmups=2', '--seed=83']
        env = dict(os.environ, SQGI_JIT='1', SQGI_JIT_THRESHOLD='1', SQGI_JIT_TRACE='1')
        run = subprocess.run(cmd, cwd=ROOT, env=env, text=True, capture_output=True)
        log = run.stdout + run.stderr
        self.assertEqual(run.returncode, 0, log[-2000:])
        for name in ('header_lines', 'header_block', 'parameter_bytes', 'header_walk',
                     'header_pairs', 'header_policy', 'matchRows', 'checkFields', 'header_end',
                     'header_presence', 'request_plan', 'admission_limits', 'cache_eligibility',
                     'decodeField'):
            self.assertIn(f"executed native proto '{name}'", log)
        if backend == 'x64':
            self.assertIn('record loop record_updates ', log)
        reference = subprocess.check_output(
            [sys.executable, 'demo/benchmarks/python_application_workloads.py', '4099', '0', '83'],
            cwd=ROOT, text=True)
        expected = parse(reference, APPLICATION_COUNT, {'filter_stream'})
        observed = parse(run.stdout, APPLICATION_COUNT, {'filter_stream'})
        self.assertEqual(expected.keys(), observed.keys())
        # Seed 83 starts with the short reply. Only Date survives there.
        # The long reply retains both cookies and excludes Server.
        self.assertEqual(observed['header_pairs']['checksum'], 2050 * 13 + 2049 * 218)
        self.assertEqual(observed['header_policy']['checksum'], 2050 * 7 + 2049 * 8)
        # The partial cycle starts on the oversized request, then a good
        # request and a malformed one. Both complete response rows match.
        self.assertEqual(observed['header_defaults']['checksum'], 2050)
        self.assertEqual(observed['request_fields']['checksum'], 1025 * (431 + 400))
        self.assertEqual(observed['header_end']['checksum'], 1025 * 278 + 1024 * 44)
        # Only the long reply already has X-Content-Type-Options (7 bytes).
        self.assertEqual(observed['header_presence']['checksum'], 2050 * 62 + 2049 * 55)
        # A repeated field, public reply and private rewrite precede the
        # missing field in this cycle. The last cycle omits only the latter.
        self.assertEqual(observed['cache_rewrite']['checksum'], 1025 * (502 + 18 + 8) + 1024 * 8)
        # Only GET, HEAD and GET with Accept qualify. Seed 83 leaves a
        # partial cycle at indices 3, 4 and 5. Only the last one qualifies.
        self.assertEqual(observed['cache_eligibility']['checksum'], 512 * (1 + 2 + 32) + 32)
        # Seed 83 starts on field 6. After 372 cycles the remaining
        # seven fields are 6..10, 0 and 1. A shared pair loses its value.
        self.assertEqual(observed['header_templates']['checksum'], 372 * 1943 + 1404)
        # Plans start at index 3. The partial cycle omits index 2.
        self.assertEqual(observed['request_plan']['checksum'], 1025 * 6764 - 2048)
        # Exactly 2048 bytes is allowed. Only index 3 exceeds the limit.
        self.assertEqual(observed['admission_limits']['checksum'], 1025 * 413 + 3074 * 250)
        for name, row in expected.items():
            with self.subTest(case=name):
                if name == 'filter_stream':
                    self.assertTrue(math.isclose(row['checksum'], observed[name]['checksum'], rel_tol=1e-10))
                else:
                    self.assertEqual(row['checksum'], observed[name]['checksum'])

    def test_protocol(self):
        self.compare('protocol')
        # Exercise both sides of the first lookup table and cache changes.
        for n in (1, 31, 32, 33, 65):
            with self.subTest(iterations=n):
                self.compare('protocol', n=n)

    def test_columns(self):
        self.compare('columns')

    def test_maps(self):
        self.compare('maps')

    def test_dynamic_tree(self):
        self.compare('core', 'oo_dynamic_ast')
        self.compare('core', 'oo_expr_ast_eval')

    def test_nested_numeric_loops(self):
        self.compare('core', 'biquad_dsp')

    def test_private_containers(self):
        for name in ('dynamic_key_get_set', 'dynamic_member', 'hash_table_churn', 'table_nested_index', 'oo_lru_cache',
                     'array_sort_objects', 'regex_nfa_match', 'shunting_yard_eval'):
            with self.subTest(name=name):
                self.compare('core', name)

    def test_private_strings(self):
        for name in ('string_slice_search', 'ini_config_parse', 'string_case_ascii',
                     'string_concat_build', 'string_rle_encode', 'string_split_join', 'template_render'):
            with self.subTest(name=name):
                self.compare('core', name)

    def compare(self, group, only=None, n=4099):
        if not SQGI:
            self.skipTest('run through CTest or set SQGI_BIN to exercise the VM')
        if group == 'persistent':
            cases = persistent_cases()
            floats = {k for k, c in cases.items() if c['is_float']}
            python_script = 'benchmarks/persistent/harnesses/python_persistent_runner.py'
            sqgi_script = 'benchmarks/persistent/harnesses/sqgi_persistent_runner.nut'
            flags = []
        else:
            cases = self.selection(group, only)
            floats = FLOAT_KERNELS
            python_script = 'benchmarks/harnesses/python_runner.py'
            sqgi_script = 'test/test_jit_perf_correctness.nut'
            flags = [f'--kernel-set={group}']
            if only:
                flags.append(f'--case={only}')
        python = [sys.executable, python_script, str(n), '0', *flags]
        sqgi = [*SQGI, sqgi_script, '--bench', f'--iterations={n}', '--warmups=1', *flags]
        output = subprocess.check_output(python, cwd=ROOT, text=True)
        reference = parse(output, len(cases), floats)
        self.assertEqual(list(reference), list(cases))
        modes = [('0', '0'), ('1', '0')]
        backend = os.environ.get('SQGI_TEST_JIT_BACKEND')
        if backend == 'x64' or (backend == 'aarch64' and group in (
                'core', 'extended', 'steps', 'graphs', 'links', 'thresholds', 'scalar', 'ranges',
                'updates', 'buffers', 'handoffs', 'temporaries', 'captures', 'filters', 'calls', 'maps', 'keys',
                'persistent', 'traces', 'columns', 'protocol')):
            if n >= 1000:
                modes.append(('1', '1'))
        for jit, trace in modes:
            env = dict(os.environ, SQGI_JIT=jit, SQGI_JIT_THRESHOLD='1000', SQGI_JIT_TRACE=trace)
            result = subprocess.run(sqgi, cwd=ROOT, env=env, text=True, capture_output=True)
            output = result.stdout + result.stderr
            self.assertEqual(result.returncode, 0, output[-2000:])
            rows = parse(result.stdout, len(cases), floats)
            self.assertEqual(list(rows), list(cases))
            for name, row in rows.items():
                with self.subTest(jit=jit, trace=trace, kernel=name):
                    if trace == '1' and backend == 'aarch64' and name in (
                            'mixed_samples', 'csv_quoted', 'string_hash_parse', 'string_glob_match',
                            'recursive_descent_expr', 'json_mini_parse', 'quicksort_recursive',
                            'closure_event_bus', 'array_higher_order', 'burst_gate',
                            'regex_nfa_match', 'shunting_yard_eval', 'path_normalize', 'string_slice_search',
                            'ini_config_parse', 'string_case_ascii', 'string_concat_build', 'string_rle_encode',
                            'string_split_join'):
                        self.assertIn(f"executed native array arena '{name}_kernel'", output)
                    if trace == '1' and backend == 'aarch64' and name in (
                            'hash_table_churn', 'order_amendments', 'station_totals',
                            'template_render', 'word_freq_index', 'trigram_rank', 'session_expiry'):
                        self.assertIn(f"executed native table arena '{name}_kernel'", output)
                    if trace == '1' and backend == 'aarch64' and name in (
                            'subtree_score', 'oo_lru_cache', 'channel_mix', 'rollup_tree', 'array_sort_objects'):
                        self.assertIn(f"executed native object arena '{name}_kernel'", output)
                    if trace == '1' and backend == 'aarch64' and name in (
                            'undo_history', 'brush_history', 'record_shapes', 'object_member_write_fallback',
                            'packet_queue', 'spatial_grid', 'dynamic_member', 'table_nested_index',
                            'counter_banks', 'ranked_feed'):
                        self.assertIn(f"executed native record arena '{name}_kernel'", output)
                    if trace == '1' and backend == 'aarch64' and name in (
                            'interval_bins', 'biquad_dsp', 'fsm_dispatch', 'mandelbrot', 'window_match', 'stereo_dynamics',
                            'ray_reflect', 'rk4_oscillator', 'recursive_tak', 'closure_pipeline'):
                        self.assertIn(f"executed native scalar arena '{name}_kernel'", output)
                        if name in ('stereo_dynamics', 'ray_reflect'):
                            self.assertIn(f"scalarized '{name}_kernel'", output)
                    if trace == '1' and backend == 'aarch64' and name == 'dynamic_key_get_set':
                        self.assertIn(f"executed native loop in proto '{name}_kernel'", output)
                        self.assertNotIn(f"executed native table arena '{name}_kernel'", output)
                    if trace == '1' and name in ('oo_dynamic_ast', 'oo_expr_ast_eval'):
                        loop = name + '_kernel'
                        self.assertIn(f'record loop {loop} ', output)
                        self.assertIn(f"executed native loop in proto '{loop}'", output)
                        self.assertNotIn(f"backing off native loop in proto '{loop}'", output)
                        if backend == 'aarch64':
                            self.assertNotIn(f"executed native object arena '{loop}'", output)
                    if trace == '1' and (group in ('records', 'indexed', 'trees', 'graphs', 'links', 'thresholds', 'pools', 'ranges', 'updates') or
                                         (group == 'persistent' and name != 'persist_scene_graph')):
                        if group == 'persistent':
                            loop = 'run_persist_float_loop' if name in floats else 'run_persist_int_loop'
                        else:
                            loop = cases[name]['native_loop']
                        graph = group in ('graphs', 'links', 'thresholds', 'pools', 'ranges') or name in (
                            'persist_bst_ops', 'persist_lru_cache', 'persist_ecs_particles', 'pressure_control')
                        compiler = 'graph' if graph else 'record'
                        self.assertIn(f'{compiler} loop {loop} ', output)
                        self.assertIn(f"executed native loop in proto '{loop}'", output)
                        if group == 'updates':
                            self.assertNotIn(f"backing off native loop in proto '{loop}'", output)
                        if group == 'persistent':
                            self.assertIn(f'executed {compiler} callback {name}_step', output)
                    if trace == '1' and (name == 'persist_scene_graph' or
                                         (backend == 'x64' and name == 'persist_ecs_particles')):
                        self.assertIn(f'trace built {name}_step/', output)
                        self.assertIn(f"executed native proto '{name}_step' by direct call", output)
                    if trace == '1' and backend == 'x64' and (group == 'keys' or name == 'word_freq_index'):
                        # A compiled scan alone still leaves table operations in the VM.
                        self.assertIn(f"executed native proto '{name}_kernel'", output)
                    if trace == '1' and group == 'scalar':
                        self.assertIn(f"executed native loop in proto '{name}_kernel'", output)
                        self.assertNotIn(f"backing off native loop in proto '{name}_kernel'", output)
                    if trace == '1' and group in ('buffers', 'handoffs', 'temporaries', 'captures'):
                        self.assertIn(f"executed native proto '{name}_kernel'", output)
                        if backend == 'aarch64':
                            kind = {'buffers': 'array', 'captures': 'scalar'}.get(group, 'object')
                            self.assertIn(f"executed native {kind} arena '{name}_kernel'", output)
                    if trace == '1' and group == 'cycles':
                        loop = cases[name]['native_loop']
                        self.assertIn(f"executed native loop in proto '{loop}'", output)
                    if trace == '1' and group == 'protocol':
                        self.assertIn(f"executed native proto '{name}_kernel'", output)
                    if trace == '1' and name == 'wire_fields':
                        for helper in ('readName', 'readNumber'):
                            self.assertIn(f"executed native proto '{helper}'", output)
                    if trace == '1' and name == 'response_pairs':
                        self.assertIn("executed native proto 'addField'", output)
                    if trace == '1' and group == 'traces':
                        method = {'channel_mix': 'mixPair', 'rollup_tree': 'rollup'}[name]
                        self.assertIn(f'trace built {method}/', output)
                        self.assertIn(f"executed native proto '{method}' by direct call", output)
                    if trace == '1' and group == 'steps' and backend == 'x64':
                        # Verify the enclosing loop as well as each eligible
                        # direct method trace during the initial warmup.
                        self.assertIn(f"executed native proto '{name}_kernel'", output)
                        method = cases[name]['trace_method']
                        if method is not None:
                            self.assertIn(f'trace built {method}/', output)
                            self.assertIn(f"executed native proto '{method}' by direct call", output)
                    self.assertEqual(row['iterations'], n * cases[name]['scale'])
                    self.assertEqual(row['iterations'], reference[name]['iterations'])
                    actual = row['checksum']
                    expected = reference[name]['checksum']
                    if name in floats:
                        self.assertTrue(math.isclose(actual, expected, rel_tol=1e-10, abs_tol=1e-10),
                                        (actual, expected))
                    else:
                        self.assertEqual(actual, expected)


if __name__ == '__main__':
    # CTest passes the complete runner after --, including any emulator
    # and its flags. Keep the single-binary form for direct invocations.
    if '--' in sys.argv:
        index = sys.argv.index('--')
        SQGI = sys.argv[index + 1:]
        del sys.argv[index:]
        if not SQGI:
            raise SystemExit('expected an SQGI command after --')
    elif len(sys.argv) > 1 and not sys.argv[1].startswith('-'):
        SQGI = [str(Path(sys.argv.pop(1)).resolve())]
    unittest.main()
