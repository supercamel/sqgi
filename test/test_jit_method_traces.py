"""Compare JIT method, record and graph execution with the interpreter."""
import os
from pathlib import Path
import random
import subprocess
import sys
import tempfile


METHODS = 64
PASSES = 40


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


def run(command, source, enabled, trace, methods, rows, loops=(), graphs=(), callbacks=(), *, threshold=1, ir=1):
    env = {k: v for k, v in os.environ.items() if not k.startswith("SQGI_JIT")}
    env.update(SQGI_JIT=str(enabled), SQGI_JIT_TRACE=str(trace), SQGI_JIT_THRESHOLD=str(threshold),
               SQGI_JIT_IR=str(ir))
    proc = subprocess.run([*command, source.name], cwd=source.parent, env=env,
                          capture_output=True, text=True, timeout=30)
    output = proc.stdout + proc.stderr
    assert proc.returncode == 0 and "AN ERROR HAS OCCURRED" not in output, output[-2000:]
    if trace:
        for method in methods:
            assert f"trace built {method}/" in output, method
            assert f"executed native proto '{method}' by direct call" in output, method
        for compiler, names in (('record', loops), ('graph', graphs)):
            for loop in names:
                assert f"{compiler} loop {loop} " in output, loop
                assert f"executed native loop in proto '{loop}'" in output, loop
        for name in callbacks:
            assert f"executed graph callback {name}" in output, name
    values = [line for line in output.splitlines() if line.startswith("VALUE ")]
    assert len(values) == rows, output[-2000:]
    return values


def compare(command, source, methods, rows, loops=(), graphs=(), callbacks=()):
    reference = run(command, source, 0, 0, methods, rows, loops, graphs, callbacks)
    for trace in (0, 1):
        observed = run(command, source, 1, trace, methods, rows, loops, graphs, callbacks)
        for expected, actual in zip(reference, observed):
            assert actual == expected, (expected, actual)


def main(command):
    if command[0] == "--llvm-graphs":
        # Compiling the caller before the constructor has full feedback can
        # force a side exit in the middle of an inlined constructor.
        for fixture, rows in (("graph_loops", 16), ("graph_bindings", 12), ("graph_values", 8),
                              ("graph_floats", 27)):
            source = Path(__file__).resolve().parent / "cpp" / f"{fixture}.nut"
            expected = run(command[1:], source, 0, 0, (), rows)
            for ir in (0, 1):
                for threshold in (1, 2, 16, 1000, 4096):
                    actual = run(command[1:], source, 1, 0, (), rows, threshold=threshold, ir=ir)
                    assert actual == expected, (fixture, ir, threshold, expected, actual)
        return
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / "mixed.nut"
        source.write_text(generate(), encoding="utf-8")
        compare(command, source, [f"mix{i}" for i in range(METHODS)], PASSES * METHODS)
        source.write_text((Path(__file__).parent / "cpp" / "trace_integers.nut").read_text(), encoding="utf-8")
        compare(command, source, ["shiftTrace", "clampTrace", "mixedTrace", "orderTrace", "divisionTrace"], 32)
        source.write_text((Path(__file__).parent / "cpp" / "record_key_paths.nut").read_text(), encoding="utf-8")
        compare(command, source, [], 24, loops=["post_entries"])
        source.write_text((Path(__file__).parent / "cpp" / "record_callback_paths.nut").read_text(), encoding="utf-8")
        compare(command, source, [], 4, loops=["sample_pair"], graphs=["sample_conditional"],
                callbacks=["odd_weight", "even_weight"])
        source.write_text((Path(__file__).parent / "cpp" / "graph_loops.nut").read_text(), encoding="utf-8")
        compare(command, source, [], 16,
                graphs=["run_shared_loop", "run_direct_uid0_owned", "run_t10_get", "run_t10_set",
                        "run_t11_get", "run_t11_del", "run_t12_loop", "run_t12_same_frame_try",
                        "run_t13_loop", "run_t15_loop"],
                callbacks=["t01_step", "t03_step_dead", "t03_step_live", "t04_step",
                           "t06_self_assign", "t06_self_cycle"])
        source.write_text((Path(__file__).parent / "cpp" / "graph_bindings.nut").read_text(), encoding="utf-8")
        compare(command, source, [], 12,
                graphs=["run_pair", "run_moved_before", "run_moved_inside", "run_local_selected",
                        "run_make_with_ctor", "run_make_no_ctor", "run_shadow", "run_mtget",
                        "run_scalar_def", "run_temp_lifetime", "run_mixed_hub", "examine_items", "sum_readings"],
                callbacks=["gr_pre_fail", "gr_post_fail"])
        source.write_text((Path(__file__).parent / "cpp" / "graph_values.nut").read_text(), encoding="utf-8")
        compare(command, source, [], 8,
                graphs=["sum_mix", "sum_index", "sum_watched", "combine", "visit_both"], callbacks=["adjust"])
        source.write_text((Path(__file__).parent / "cpp" / "graph_floats.nut").read_text(), encoding="utf-8")
        compare(command, source, [], 27, graphs=["probe_pairs", "sum_samples", "sum_windows"])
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
