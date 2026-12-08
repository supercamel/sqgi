#!/usr/bin/env python3
"""Offline progress regressions: real dependency loop, fake package I/O/clock."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SQGI = Path(sys.argv.pop(1)).resolve()
MODULE_DIR = Path(os.environ.get("SQGIPKG_TEST_MODULE_DIR", str(ROOT / "tools/sqgipkg_lib")))

PROBE = r'''
local B = import(MODULE), GLib = import("GLib")
class Fixture extends B.SqgiPkgBuild {
    now = 0
    extracted = 0
    fail_at = 0
    function progress_time() { return now }
    function selected_configurations(opts) { return [opts] }
    function executable_available(name) { return true }
    function linux_deb_sysroot_seed_packages(opts) { return ["fixture"] }
    function resolve_linux_deb_packages(opts, seeds) {
        local packages = []
        for (local i = 0; i < 10; i++) packages.push("fixture-" + i)
        return packages
    }
    function linux_deb_sysroot_package_installed(opts, name) { return false }
    function prefetch_linux_debs(opts, ordered) {}
    function ensure_linux_sysroot_compat_links(opts) {}
    function extract_linux_deb_to_sysroot(opts, name) {
        this.info("downloading Linux package " + name)
        extracted++
        if (extracted == fail_at) throw "fixture network failure"
        now += 10000000
        this.info("installed Linux package into sysroot: " + name)
    }
}
local p = Fixture(), opts = p.new_options()
p.verbose_output = VERBOSE
p.machine_output = MACHINE
p.fail_at = FAIL_AT
opts.linux.deb.download = true
opts.linux.sysroot = GLib.get_current_dir() + "/sysroot"
opts.appimage_arch = "aarch64"
p.begin_build_result(opts, "result.json")
p.report_build_progress(opts, "preparing")
local caught = null
try { p.ensure_linux_deb_sysroot_packages(opts) } catch (e) { caught = e }
if (p.dependency_progress != null) throw "suppression leaked out of dependency loop"
p.info("ordinary output after preparation")
p.finish_build_result(caught == null ? "succeeded" : "failed")
if (caught != null) { print(caught + "\n"); return 7 }
return 0
'''


class Progress(unittest.TestCase):
    def run_case(self, *, verbose=False, machine=False, fail_at=0):
        folder = tempfile.TemporaryDirectory(prefix="sqgipkg progress ")
        self.addCleanup(folder.cleanup)
        root = Path(folder.name)
        source = (PROBE.replace("MODULE", json.dumps(str(MODULE_DIR / "build.nut")))
                  .replace("VERBOSE", str(verbose).lower()).replace("MACHINE", str(machine).lower())
                  .replace("FAIL_AT", str(fail_at)))
        (root / "probe.nut").write_text(source)
        env = dict(os.environ, XDG_CACHE_HOME=str(root / "cache"))
        result = subprocess.run([str(SQGI), str(root / "probe.nut")], cwd=root,
                                env=env, capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 7 if fail_at else 0, result.stdout + result.stderr)
        report = json.loads((root / "result.json").read_text())
        detail = Path(report["progress"]["work"]["log_path"]).read_text()
        return result, report, detail

    def test_compact_progress_preserves_details_and_reports_completion(self):
        result, report, detail = self.run_case()
        self.assertNotIn("downloading Linux package", result.stdout + result.stderr)
        self.assertEqual(detail.count("downloading Linux package"), 10)
        self.assertEqual(detail.count("installed Linux package"), 10)
        self.assertIn("check again in 120 seconds", result.stderr)
        self.assertEqual(result.stderr.count("check again in"), 1)
        self.assertIn("6/10 packages ready", result.stderr)
        self.assertNotIn("5/10 packages ready", result.stderr)
        self.assertIn("complete (10/10)", result.stderr)
        self.assertIn("ordinary output after preparation", result.stdout)
        self.assertEqual(report["status"], "succeeded")
        self.assertEqual(report["poll_after_seconds"], 0)
        self.assertFalse(report["action_required"])
        work = report["progress"]["work"]
        self.assertEqual(work["completed"], 10)
        self.assertEqual(work["elapsed_seconds"], 100)
        self.assertIsNone(work["eta_seconds"])
        self.assertEqual(work["poll_after_seconds"], 0)

    def test_verbose_retains_package_output(self):
        result, _, detail = self.run_case(verbose=True)
        self.assertEqual(result.stdout.count("downloading Linux package"), 10)
        self.assertEqual(detail.count("downloading Linux package"), 10)

    def test_failure_is_visible_and_diagnostics_remain_readable(self):
        result, report, detail = self.run_case(fail_at=4)
        self.assertIn("fixture network failure", result.stdout)
        self.assertIn("failed (3/10)", result.stderr)
        self.assertIn("Dependency preparation failed: fixture network failure", detail)
        self.assertIn("ordinary output after preparation", result.stdout)
        self.assertEqual(report["status"], "failed")
        self.assertTrue(report["action_required"])
        self.assertEqual(report["poll_after_seconds"], 0)
        self.assertEqual(report["progress"]["work"]["status"], "failed")

    def test_machine_output_stays_silent(self):
        result, report, detail = self.run_case(machine=True)
        self.assertEqual(result.stdout + result.stderr, "")
        self.assertEqual(report["status"], "succeeded")
        self.assertIn("downloading Linux package", detail)

    def test_verbose_is_discoverable_in_both_help_views(self):
        for flag in ["--help", "--help-all"]:
            result = subprocess.run([str(SQGI), str(ROOT / "tools/sqgipkg"), flag],
                                    capture_output=True, text=True, check=True)
            self.assertIn("--verbose", result.stdout)


if __name__ == "__main__":
    unittest.main()
