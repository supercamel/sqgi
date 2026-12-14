"""Verify async method and GLib callback execution against the interpreter."""
import os
from pathlib import Path
import re
import subprocess
import sys


SCRIPT = Path(__file__).with_suffix(".nut")


def run(command, enabled, threshold, trace, ir, script=SCRIPT):
    env = {k: v for k, v in os.environ.items() if not k.startswith("SQGI_JIT")}
    env.update(SQGI_JIT=str(enabled), SQGI_JIT_THRESHOLD=str(threshold),
               SQGI_JIT_TRACE=str(trace), SQGI_JIT_IR=str(ir))
    proc = subprocess.run([*command, str(script)], env=env, timeout=20,
                          text=True, capture_output=True)
    output = proc.stdout + proc.stderr
    # A caught wakeupthrow must not also invoke the unhandled error hook.
    marker = "async methods and callbacks passed" if script == SCRIPT else f"{script.name} passed"
    if proc.returncode or "AN ERROR HAS OCCURRED" in output or marker not in output:
        raise AssertionError(output)
    values = [line for line in output.splitlines() if line.startswith("VALUE ")]
    if script == SCRIPT and len(values) != 66:
        raise AssertionError(output)
    return values, output


def check_native(backend, output):
    for callback in ("stop_glib_timer", "stop_glib_idle", "stop_sqgi_timer"):
        if f"executed native proto '{callback}' as root" not in output:
            raise AssertionError(f"Missing native {callback}\n{output}")
    if backend == "x64":
        # Each loop header is reported once. Both sides of await must run.
        headers = re.findall(r"executed native loop in proto 'resume_work' at ip (\d+)", output)
        if len(set(headers)) != 2 or "executed native loop in proto 'on_tick'" not in output:
            raise AssertionError(output)
        if ("record loop accumulate_ticks " not in output or
                "executed native loop in proto 'accumulate_ticks'" not in output):
            raise AssertionError("Missing nested method loop in GLib timeout\n" + output)
        if ("graph loop sample_ticks " not in output or
                "executed native loop in proto 'sample_ticks'" not in output):
            raise AssertionError("Missing native array loop in GLib timeout\n" + output)
        for callback in ("swap_left", "swap_right"):
            if f"executed graph callback {callback}" not in output:
                raise AssertionError(f"Missing native GLib callback variant {callback}\n{output}")
    elif backend == "llvm":
        for method in ("resume_work", "yield_once"):
            if f"suspended native proto '{method}'" not in output:
                raise AssertionError(f"Missing native suspension in {method}\n{output}")
        if "executed native proto 'on_tick' as root" not in output:
            raise AssertionError(output)


def main(backend, command):
    expected, _ = run(command, 0, 1, 0, 0)
    callbacks = {
        SCRIPT.with_name("test_callback_async_lifetime.nut"): ("repeat_tick", "retire_tick"),
        SCRIPT.with_name("test_signal_async_connect.nut"): ("id_changed",),
    }
    for script in callbacks:
        run(command, 0, 1, 0, 0, script)
    run(command, 1, 1, 0, 1, SCRIPT.with_name("test_async_stack_balance.nut"))
    run(command, 1, 1, 0, 1, SCRIPT.with_name("test_inline_async.nut"))
    for ir in ((0, 1) if backend == "llvm" else (1,)):
        for script, names in callbacks.items():
            _, output = run(command, 1, 1, 1, ir, script)
            for callback in names:
                marker = (f"executed native loop in proto '{callback}'" if backend == "x64" else
                          f"executed native proto '{callback}' as root")
                if marker not in output:
                    raise AssertionError(f"Missing native callback {callback}\n{output}")
        for threshold, trace in ((1, 1), (2, 1), (1000, 0)):
            values, output = run(command, 1, threshold, trace, ir)
            if values != expected:
                raise AssertionError((backend, ir, threshold, expected, values))
            if trace:
                check_native(backend, output)
        if backend == "llvm":
            _, output = run(command, 1, 2, 1, ir, SCRIPT.with_name("test_jit_async_suspend.nut"))
            for method in ("async_bool_default", "async_captured_result", "async_add_one",
                           "async_loop_accum", "async_vinst_across_await", "coro_suspend"):
                if f"suspended native proto '{method}'" not in output:
                    raise AssertionError(f"Missing native suspension in {method}\n{output}")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2:])
