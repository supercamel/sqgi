"""Compare JIT method, record, graph and array execution with the interpreter."""
import os
from pathlib import Path
import random
import re
import subprocess
import sys
import tempfile


METHODS = 64
PASSES = 40


def record_inputs():
    # The branch reads f0 twice overall. Count distinct inputs, not reads.
    # Exceeding the projection limit must leave the original program intact.
    lines = []
    for n in (32, 33):
        fields = ", ".join(f"f{i} = {i * 3 - 1}" for i in range(n))
        total = " + ".join(f"cfg.f{i}" for i in range(n))
        lines.extend([f"function fields{n}(cfg) {{",
                      "if (cfg.f0 < -1000) return -1",
                      "local row = { value = 7 }",
                      f"row.value += {total}", "return row.value", "}",
                      f"local config{n} = {{ {fields} }}",
                      "for (local i = 0; i < 4; ++i) {",
                      f"config{n}.f0 += 3",
                      f'print("VALUE " + fields{n}(config{n}) + "\\n")', "}"])
    return "\n".join(lines)


def record_keys():
    # Touch every identity, including the high bit. A further distinct key
    # must still be readable even though the arena cannot describe the set.
    lines = []
    for n in (2, 32, 33):
        keys = ", ".join(f'"p{i}"' for i in range(n))
        fields = ", ".join(f"p{i} = {10 * i}" for i in range(n))
        lines.extend([f"function keys{n}(index) {{",
                      f"local names = [{keys}], row = {{ {fields} }}",
                      f"local name = names[index % {n}]",
                      "for (local j = 0; j < 3; ++j) row[name] += index", "return row[name] + row.p0", "}",
                      f"for (local i = 0; i < {2 * n}; ++i)",
                      f'    print("VALUE " + keys{n}(i) + "\\n")'])
    return "\n".join(lines)


def wide_methods():
    # Repeated guarded updates keep the bytecode of each method small.
    # The inlined trace crosses several buffer boundaries.
    updates = "\n".join("        x += delta; if (x < 0.0) x = -x" for _ in range(48))

    def method(name, count):
        calls = "\n".join("        x = this.advance(x, delta)" for _ in range(count))
        return f"""
    function {name}(delta, flip) {{
        local x = this.total
        this.visits += 1
{calls}
        this.total = x
        if (flip) this.total = -x
        return this.total
    }}"""

    # Flip only after the writes to exercise late guard failure and replay.
    # The visit count detects accidental double publication.
    return f"""
class Counter {{
    total = 0.5
    visits = 0
    function advance(x, delta) {{
{updates}
        return x
    }}
{method("large_update", 16)}
{method("over_budget", 70)}
}}
local c = Counter()
for (local i = 0; i < 12; ++i) {{
    local result = c.large_update(0.125, i == 5)
    printf("VALUE %.17g %.17g %d\\n", result, c.total, c.visits)
}}
for (local i = 0; i < 4; ++i) {{
    local result = c.over_budget(0.25, i == 2)
    printf("VALUE %.17g %.17g %d\\n", result, c.total, c.visits)
}}
"""


def numeric_calls():
    # Exceed the x64 inlining budget for one method. Its two arguments
    # switch types independently, including across an out-of-line call.
    work = "\n".join("        result += 0.25" for _ in range(70))
    return """
class Reading {
    prev = 5
    function adjust(x, y) {
        local old = this.prev
        local saved = (this.prev = x)
        local result = (saved - y) * 0.5 + old * 0.25
""" + work + """
        return result
    }
}
function readings(n) {
    local cell = Reading(), total = 0.0
    for (local i = 0; i < n; ++i) {
        total += cell.adjust(i - 2, i + 0.5)
        total += cell.adjust(i * 0.25, i + 1)
    }
    return total + cell.prev * 0.125
}
foreach (n in [1, 3, 64, 0, 17, 2])
    printf("VALUE %.17g\\n", readings(n))
"""


def coefficient_loops():
    # Leave room for repeated literals, then fill the volatile FP register
    # bank and force spills. Compare all significant digits with the VM.
    lines = []
    for n in (4, 16, 32):
        lines.append(f"function coefficients{n}(x, n) {{")
        lines.extend(f"local v{i} = x + {i}.5" for i in range(n))
        lines.extend(["for (local i = 0; i < n; ++i) {", "for (local j = 0; j < 3; ++j) {"])
        for i in range(n):
            lines.append(f"v{i} = v{i} * {(i + 1) / 37!r} + 0.00451")
        lines.extend(["}}", "return " + " + ".join(f"v{i}" for i in range(n)), "}",
                      "for (local i = 0; i < 8; ++i)",
                      f'    printf("VALUE %.17g\\n", coefficients{n}((i - 4) * 0.3, i))'])
    return "\n".join(lines)


def field_spills():
    # Hold more doubles live than either architecture can keep in registers.
    # Negation and complement mix integer scratch with the spilled doubles.
    lines = ["class Accumulator { delta = 0.125", "function update(i) {"]
    for index in range(32):
        lines.append(f"local x{index} = this.delta + {index}.5")
    lines.extend(["local sum = " + "+".join(f"x{(i * 13) % 32}" for i in range(32)),
                  "this.delta = ((~(-i)) & 15) * 0.0625", "return sum", "}", "}",
                  "function accumulate(a, n) { local total = 0.0",
                  "for (local i = 0; i < n; ++i) total += a.update(i)",
                  "return total", "}", "local a = Accumulator()",
                  "foreach (n in [85, 167, 256]) { local sum = accumulate(a, n)",
                  'printf("VALUE %d %d\\n", castf2i(sum), castf2i(a.delta))', "}"])
    return "\n".join(lines)


def array_spills():
    # Keep more values live across append's growth path than the register
    # allocator can fit in either its floating-point or integer registers.
    lines = ["function resize_spills(n, x) {", "local data = [x]"]
    for i in range(25):
        lines.extend([f"local f{i} = x + {i}.25", f"local k{i} = n - {i}"])
    lines.append("for (local i=0; i<n; ++i) data.append(x + i)")
    lines.append("return data[n] + " + "+".join(f"f{i} * k{i}" for i in range(25)))
    lines.extend(["}", "foreach(n in [15, 16, 17, 63, 64, 65, 257])",
                  '    printf("VALUE %d %d\\n", n, castf2i(resize_spills(n, -3.125)))'])
    return "\n".join(lines)


def nested_spills():
    # Both caller frames have live values when the inner method grows
    # an array and calls a math helper. Writes to parameters stay local.
    lines = ["class Processor {", "function sample(n, x) {",
             "local data = [x]", "n += 2", "x *= 0.5",
             "for (local i=0; i<n; ++i) data.append(x + i)",
             "return data[n] + sin(x)", "}",
             "function process(n, x) {", "local delta = x + 5.0",
             "local result = this.sample(n, x)",
             "return result + delta + n + x", "}", "}",
             "function nested_spills(n, x) {", "local p = Processor()"]
    for i in range(26):
        lines.extend([f"local f{i} = x + {i}.125", f"local k{i} = n - {i}"])
    lines.append("local sum = p.process(n, x)")
    lines.append("return sum + " + "+".join(f"f{i} * k{i}" for i in range(26)))
    lines.extend(["}", "foreach(n in [13, 14, 15, 62, 63, 127, 4099])",
                  '    printf("VALUE %d %d\\n", n, castf2i(nested_spills(n, -2.75)))'])
    return "\n".join(lines)


def generate():
    # Using every local in the final sum keeps values live across math calls.
    # Repeated operands exercise both register reuse and spills.
    rng = random.Random(12966)
    lines = ["class Graph { counter=0.0"]
    for index in range(METHODS):
        lines.extend([f"function mix{index}(a,b,c) {{", "this.counter+=1.0",
                      "local x0=a, x1=b, x2=c"])
        for i in range(3, 65):
            x, y, z = [f"x{rng.randrange(i)}" for _ in range(3)]
            expr = rng.choice([
                f"{x}+{y}", f"{x}-{y}", f"{x}*0.125", f"{x}/(1.0+fabs({y}))",
                f"-{x}", f"max({x},{y})", f"min({x},{y})", f"sqrt(abs({y}))",
                f"{x}*{x}/(2.0+fabs({x}))", f"lerp({x},{y},0.25)",
                f"sin({x})+cos({z})", f"{x}*{y}*0.00001", f"atan2({x},{y})",
                f"{x} < {y} ? {z} : {x}", f"{x} >= {y} ? {x} : {z}",
            ])
            lines.append(f"local x{i}={expr}")
        lines.extend(["return " + "+".join(f"x{i}" for i in range(65)), "}"])
    # Repeat the initial path before changing branch outcomes.
    lines.extend(["}", "local obj=Graph()", f"for(local it=0;it<{PASSES};++it) {{",
                  "local i=it<7 ? 0 : it-7",
                  "local a=(i-15.0)*0.125, b=(i%8)*0.25, c=(i-7.5)/8.0"])
    for j in range(METHODS):
        lines.append(f'printf("VALUE %d %d %.17g %.17g\\n",i,{j},obj.mix{j}(a,b,c),obj.counter)')
    lines.append("}")
    return "\n".join(lines)


def run(command, source, enabled, trace, methods, rows, loops=(), graphs=(), callbacks=(), *,
        threshold=1, ir=1, native=(), native_loops=(), arenas=(), objects=(), scalars=(), rejected_objects=(),
        rejected_graphs=(), records=(), rejected_records=(), wide_traces=(), limited_traces=()):
    env = {k: v for k, v in os.environ.items() if not k.startswith("SQGI_JIT")}
    env.update(SQGI_JIT=str(enabled), SQGI_JIT_TRACE=str(trace), SQGI_JIT_THRESHOLD=str(threshold),
               SQGI_JIT_IR=str(ir))
    proc = subprocess.run([*command, source.name], cwd=source.parent, env=env,
                          capture_output=True, text=True, timeout=30)
    output = proc.stdout + proc.stderr
    assert proc.returncode == 0 and "AN ERROR HAS OCCURRED" not in output, output[-2000:]
    if trace:
        for name in arenas:
            assert f"executed native array arena '{name}'" in output, name
        for name in records:
            assert f"executed native record arena '{name}'" in output, name
        for name in rejected_records:
            assert f"executed native record arena '{name}'" not in output, name
        for name in objects:
            assert f"executed native object arena '{name}'" in output, name
        for name in rejected_objects:
            assert f"executed native object arena '{name}'" not in output, name
        for name in scalars:
            assert f"executed native scalar arena '{name}'" in output, name
        for name in native:
            assert f"executed native proto '{name}'" in output, name
        for name in native_loops:
            assert f"executed native loop in proto '{name}'" in output, name
        for method in methods:
            assert f"trace built {method}/" in output, method
            assert f"executed native proto '{method}' by direct call" in output, method
        for method in wide_traces:
            info = re.search(rf"trace built {method}/.*? bytes=(\d+)", output)
            assert info and int(info.group(1)) > 8192, method
            assert f"trace miss {method}/" in output, method
        for method in limited_traces:
            assert f"trace code limit {method}/" in output, method
            assert f"trace built {method}/" not in output, method
        for compiler, names in (('record', loops), ('graph', graphs)):
            for loop in names:
                assert f"{compiler} loop {loop} " in output, loop
                assert f"executed native loop in proto '{loop}'" in output, loop
        for name in rejected_graphs:
            assert f"graph loop {name} " not in output, name
        for name in callbacks:
            assert f"executed graph callback {name}" in output, name
    values = [line for line in output.splitlines() if line.startswith("VALUE ")]
    assert len(values) == rows, output[-2000:]
    return values


def compare(command, source, methods, rows, loops=(), graphs=(), callbacks=(), **options):
    reference = run(command, source, 0, 0, methods, rows, loops, graphs, callbacks)
    for trace in (0, 1):
        observed = run(command, source, 1, trace, methods, rows, loops, graphs, callbacks, **options)
        for expected, actual in zip(reference, observed):
            assert actual == expected, (expected, actual)


def main(command):
    fixtures = Path(__file__).resolve().parent / "cpp"
    invalid = ["invalid_div", "invalid_sub", "invalid_mul", "invalid_add", "invalid_mix"]
    order = fixtures / "float_loop_order.nut"
    updates = fixtures / "method_updates.nut"
    is_arm = command[0] == "--aarch64-floats"
    is_x64 = not is_arm and command[0] != "--llvm-graphs"
    runner = command[1:] if is_arm or command[0] == "--llvm-graphs" else command
    arrays = ["retain_previous", "resize_alias", "switch_buffers", "signed_updates",
              "read_after_pop", "empty_pop", "previous_fill", "array_order"]
    compare(runner, fixtures / "array_arena.nut", [], 123, arenas=arrays if is_arm else ())
    compare(runner, fixtures / "arena_sort.nut", [], 19,
            objects=["sort_ranked", "sort_rows"] if is_arm else (),
            arenas=["sort_values"] if is_arm else (),
            rejected_objects=["sort_mutating"] if is_arm else ())
    objects = ["meter_total", "pair_total", "reading_total", "counter_total"]
    compare(runner, fixtures / "object_arena.nut", [], 72, objects=objects if is_arm else ())
    for threshold in ((1, 1000) if is_arm else (1,)):
        compare(runner, fixtures / "record_arena.nut", [], 34, threshold=threshold,
                native=("select_slot",) if is_x64 else (),
                records=("bin_changes", "total_stock", "select_slot") if is_arm else (),
                loops=("total_stock",) if is_arm and threshold == 1000 else (),
                rejected_records=("with_receiver", "apply_credit", "mixed_keys") if is_arm else ())
        members = ("sample_cells", "numeric_fields", "numeric_difference")
        compare(runner, fixtures / "mixed_members.nut", [], 20, threshold=threshold,
                native=members if is_x64 else (), objects=members if is_arm else (),
                rejected_objects=("branching_cell", "returning_cell", "bitwise_cell", "nullable_cell")
                if is_arm else ())
        compare(runner, fixtures / "closure_arena.nut", [], 14, threshold=threshold,
                scalars=("meter_pair", "shared_meter", "streamed_meter") if is_arm else (),
                arenas=("meter_batch",) if is_arm else ())
    if is_arm:
        compare(runner, fixtures / "object_arena.nut", [], 72, objects=objects, threshold=1000)
    compare(runner, fixtures / "integer_loops.nut", [], 18,
            scalars=("accumulate_words", "signed_steps", "guarded_choice") if is_arm else ())
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / "record_inputs.nut"
        source.write_text(record_inputs(), encoding="utf-8")
        compare(runner, source, [], 8, records=("fields32",) if is_arm else (),
                rejected_records=("fields33",) if is_arm else ())
        source = Path(folder) / "record_keys.nut"
        source.write_text(record_keys(), encoding="utf-8")
        compare(runner, source, [], 134, records=("keys2", "keys32") if is_arm else (),
                native=("keys2", "keys32") if is_x64 else (),
                rejected_records=("keys33",) if is_arm else ())
        if is_arm:
            source = Path(folder) / "wide_methods.nut"
            source.write_text(wide_methods(), encoding="utf-8")
            compare(runner, source, ["large_update"], 16,
                    wide_traces=["large_update"], limited_traces=["over_budget"])
        source = Path(folder) / "numeric_calls.nut"
        source.write_text(numeric_calls(), encoding="utf-8")
        compare(runner, source, [], 6, native=("readings",) if is_x64 else ())
        source = Path(folder) / "coefficient_loops.nut"
        source.write_text(coefficient_loops(), encoding="utf-8")
        compare(runner, source, [], 24,
                scalars=("coefficients4", "coefficients16", "coefficients32") if is_arm else ())
        source = Path(folder) / "array_spills.nut"
        source.write_text(array_spills(), encoding="utf-8")
        compare(runner, source, [], 7, arenas=["resize_spills"] if is_arm else ())
        source.write_text(nested_spills(), encoding="utf-8")
        compare(runner, source, [], 7, objects=["nested_spills"] if is_arm else ())
    if command[0] != "--llvm-graphs":
        graphs = ["alternating_readings", "conditional_reads", "join_field", "join_alias", "wide_values",
                  "bill_items", "issue_tickets"]
        for threshold in (1, 1000):
            compare(runner, fixtures / "graph_modulo.nut", [], 24, threshold=threshold,
                    graphs=["sum_residues", "process_readings", "read_window", "reset_cursor"] if is_arm else ())
        compare(runner, fixtures / "graph_updates.nut", [], 12, graphs=graphs)
        for threshold in (1, 1000):
            compare(runner, fixtures / "graph_links.nut", [], 16,
                    graphs=["read_links", "write_links"], threshold=threshold)
        compare(runner, updates, [], 32, loops=["alternate_signs"],
                graphs=["advance_channels", "apply_steps"])
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "spills.nut"
            source.write_text(field_spills(), encoding="utf-8")
            compare(runner, source, [], 3, graphs=["accumulate"])
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "mixed.nut"
            source.write_text(generate(), encoding="utf-8")
            compare(runner, source, [f"mix{i}" for i in range(METHODS)], PASSES * METHODS)
        compare(runner, fixtures / "trace_integers.nut",
                ["shiftTrace", "clampTrace", "mixedTrace", "orderTrace", "divisionTrace"], 32)
        compare(runner, fixtures / "trace_bindings.nut", ["publishSample", "callSelected"], 192)
        # The ARM emitter reserves space for each displaced reference once
        # per outer iteration. A nested allocating loop must stay out of it.
        for threshold in (1, 1000):
            compare(runner, fixtures / "graph_ownership.nut", [], 5, threshold=threshold,
                    graphs=["sum_history"] if is_arm else ["sum_history", "rotate_history"],
                    rejected_graphs=["rotate_history"] if is_arm else ())
        compare(runner, fixtures / "graph_loops.nut", [], 16,
                graphs=["run_shared_loop", "run_direct_uid0_owned", "run_t10_get", "run_t10_set",
                        "run_t11_get", "run_t11_del", "run_t12_loop", "run_t12_same_frame_try",
                        "run_t13_loop", "run_t15_loop"],
                callbacks=["t01_step", "t03_step_dead", "t03_step_live", "t04_step",
                           "t06_self_assign", "t06_self_cycle"])
        compare(runner, fixtures / "graph_bindings.nut", [], 12,
                graphs=["run_pair", "run_moved_before", "run_moved_inside", "run_local_selected",
                        "run_make_with_ctor", "run_make_no_ctor", "run_shadow", "run_mtget",
                        "run_scalar_def", "run_temp_lifetime", "run_mixed_hub", "examine_items", "sum_readings"],
                callbacks=["gr_pre_fail", "gr_post_fail"])
        compare(runner, fixtures / "graph_values.nut", [], 8,
                graphs=["sum_mix", "sum_index", "sum_watched", "combine", "visit_both"], callbacks=["adjust"])
        compare(runner, fixtures / "graph_floats.nut", [], 91, native=["update"] if is_arm else (),
                graphs=["probe_pairs", "sum_samples", "sum_windows", "run_selections"])
    if is_arm:
        compare(command[1:], order, [], 81, native=invalid, native_loops=["select_pair", "count_steps"])
        return
    if command[0] == "--llvm-graphs":
        compare(runner, fixtures / "array_arena.nut", [], 123, ir=0)
        for ir in (0, 1):
            compare(command[1:], order, [], 81, native=invalid, ir=ir)
        # Compiling the caller before the constructor has full feedback can
        # force a side exit in the middle of an inlined constructor.
        for fixture, rows in (("graph_loops", 16), ("graph_ownership", 5),
                              ("graph_bindings", 12), ("graph_values", 8), ("graph_links", 16),
                              ("graph_updates", 12), ("graph_floats", 91), ("method_updates", 32)):
            source = fixtures / f"{fixture}.nut"
            expected = run(command[1:], source, 0, 0, (), rows)
            for ir in (0, 1):
                for threshold in (1, 2, 16, 1000, 4096):
                    actual = run(command[1:], source, 1, 0, (), rows, threshold=threshold, ir=ir)
                    assert actual == expected, (fixture, ir, threshold, expected, actual)
        return
    compare(command, order, [], 81, native=invalid + ["choose_gt", "choose_le"], native_loops=["count_steps"])
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / "mixed.nut"
        source.write_text((Path(__file__).parent / "cpp" / "record_key_paths.nut").read_text(), encoding="utf-8")
        compare(command, source, [], 24, loops=["post_entries"])
        source.write_text((Path(__file__).parent / "cpp" / "record_callback_paths.nut").read_text(), encoding="utf-8")
        compare(command, source, [], 4, loops=["sample_pair"], graphs=["sample_conditional"],
                callbacks=["odd_weight", "even_weight"])
        # Exercise the AST method outside the higher-order loop. In the
        # persistent runner the loop can now inline the whole callback.
        bench = Path(__file__).resolve().parents[1] / "benchmarks"
        source.write_text(
            (bench / "cases/oo_dynamic_ast/oo_dynamic_ast.nut").read_text() + "\n" +
            (bench / "persistent/cases/persist_poly_ast/persist_poly_ast.nut").read_text() + """
local tree = persist_poly_ast_setup()
for (local i = 0; i < 96; ++i) {
    if (i == 32) tree.l = tree.r
    if (i == 64) tree = persist_poly_ast_setup()
    printf("VALUE %d %d\\n", i, persist_poly_ast_step(tree, i))
}
""", encoding="utf-8")
        compare(command, source, ["persist_poly_ast_step"], 96)


if __name__ == "__main__":
    main(sys.argv[1:])
