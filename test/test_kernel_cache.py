#!/usr/bin/env python3
"""Regression tests for the on-disk .sqko native object cache for .sqk kernels."""
import os
import subprocess
import sys
import tempfile


RESULT_PREFIX = "cache-result="


def run_sqgi(cmd_prefix, script, env_extra):
    env = os.environ.copy()
    # Each child chooses its own cache mode, even in a no-inlining test run.
    env.pop("SQGI_KERNEL_NOINLINE", None)
    env.pop("SQGI_KERNEL_DUMP_IR", None)
    env.update(env_extra)
    proc = subprocess.run(
        cmd_prefix + [script],
        env=env,
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise AssertionError(
            f"sqgi exited with {proc.returncode}\n"
            f"stdout:\n{proc.stdout}\n"
            f"stderr:\n{proc.stderr}"
        )
    # The Wine runner merges stderr into stdout, including LLVM's IR dump.
    if "SQGI_KERNEL_DUMP_IR" in env_extra:
        assert "; kernel function:" in proc.stderr + proc.stdout, "missing kernel IR dump"
    results = [line[len(RESULT_PREFIX):] for line in proc.stdout.splitlines()
               if line.startswith(RESULT_PREFIX)]
    assert len(results) == 1, f"expected exactly one cache result, got {proc.stdout!r}"
    return results[0]


def main():
    if len(sys.argv) < 2:
        raise SystemExit("usage: test_kernel_cache.py [emulator...] <sqgi-bin>")
    cmd_prefix = sys.argv[1:]

    with tempfile.TemporaryDirectory(prefix="sqgi-kernel-cache-test-") as tmp:
        cache_dir = os.path.join(tmp, "cache")
        kernel_path = os.path.join(tmp, "math_mod.sqk")
        script_path = os.path.join(tmp, "run.nut")

        # Include both arithmetic and non-intrinsic math builtins (cbrt, isnan)
        # to verify cross-process ASLR-safe symbol resolution on cache hit.
        kernel_v1 = """
export function calc(x: f64): f64 {
    if (isnan(x)) { return 0.0; }
    return cbrt(x) + 1.0;
}
"""
        kernel_v2 = """
export function calc(x: f64): f64 {
    return cbrt(x) + 10.0;
}
"""
        script_src = f"""
local m = import("{kernel_path.replace(os.sep, "/")}");
print("{RESULT_PREFIX}" + m.calc(27.0) + "\\n");
"""
        with open(kernel_path, "w", encoding="utf-8") as f:
            f.write(kernel_v1)
        with open(script_path, "w", encoding="utf-8") as f:
            f.write(script_src)

        env = {"SQGI_KERNEL_CACHE_DIR": cache_dir, "SQGI_KERNEL_CACHE": "1"}

        # 1. Cold compile populates the cache with one .sqko file.
        out1 = run_sqgi(cmd_prefix, script_path, env)
        assert float(out1) == 4.0, f"expected 4.0, got {out1!r}"
        entries = [n for n in os.listdir(cache_dir) if n.endswith(".sqko")]
        assert len(entries) == 1, f"expected 1 .sqko entry, got {entries}"
        sqko_path = os.path.join(cache_dir, entries[0])
        mtime1 = os.path.getmtime(sqko_path)

        # 2. Second process hits the cache without rewriting the file and
        # executes non-intrinsic math builtins safely under ASLR.
        out2 = run_sqgi(cmd_prefix, script_path, env)
        assert float(out2) == 4.0, f"expected 4.0 on cache hit, got {out2!r}"
        assert os.path.getmtime(sqko_path) == mtime1, "cache file was unexpectedly rewritten on hit"

        # 3. Corrupted cache entry gracefully falls back to recompilation.
        with open(sqko_path, "wb") as f:
            f.write(b"SQKO0001\x01\x00\x00\x00\x00\x00\x00\x00corrupted-object-bytes")
        out3 = run_sqgi(cmd_prefix, script_path, env)
        assert float(out3) == 4.0, f"expected 4.0 after corrupt cache fallback, got {out3!r}"
        assert os.path.getsize(sqko_path) > 64, "corrupt cache entry was not regenerated"

        # 4. Modified kernel source produces a new cache key and updated result.
        with open(kernel_path, "w", encoding="utf-8") as f:
            f.write(kernel_v2)
        out4 = run_sqgi(cmd_prefix, script_path, env)
        assert float(out4) == 13.0, f"expected 13.0 after source edit, got {out4!r}"
        entries_after = [n for n in os.listdir(cache_dir) if n.endswith(".sqko")]
        assert len(entries_after) == 2, f"expected 2 .sqko entries after edit, got {entries_after}"

        # 5. SQGI_KERNEL_CACHE=0 bypasses reading and writing the cache.
        disabled_dir = os.path.join(tmp, "disabled_cache")
        out5 = run_sqgi(
            cmd_prefix,
            script_path,
            {"SQGI_KERNEL_CACHE_DIR": disabled_dir, "SQGI_KERNEL_CACHE": "0"},
        )
        assert float(out5) == 13.0, f"expected 13.0 with cache disabled, got {out5!r}"
        assert not os.path.exists(disabled_dir), "cache dir should not be created when SQGI_KERNEL_CACHE=0"

        # Debug modes require a fresh compile even when caching is enabled.
        for flag in ("SQGI_KERNEL_NOINLINE", "SQGI_KERNEL_DUMP_IR"):
            debug_dir = os.path.join(tmp, flag)
            out = run_sqgi(cmd_prefix, script_path, {
                "SQGI_KERNEL_CACHE_DIR": debug_dir, "SQGI_KERNEL_CACHE": "1", flag: "1",
            })
            assert float(out) == 13.0, f"unexpected result with {flag}: {out!r}"
            assert not os.path.exists(debug_dir), f"{flag} should bypass the cache"

    print("kernel cache tests passed")


if __name__ == "__main__":
    main()
