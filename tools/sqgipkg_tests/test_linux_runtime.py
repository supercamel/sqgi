#!/usr/bin/env python3
"""Prebuilt Linux runtime selection and staging; no network downloads."""
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SQGI = Path(sys.argv.pop(1)).resolve()
TOOL = ROOT / 'tools/sqgipkg'


class LinuxRuntime(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='sqgipkg linux runtime ')
        self.root = Path(self.tmp.name)
        (self.root / 'main.nut').write_text('print("hello\\n")\n')

    def tearDown(self):
        self.tmp.cleanup()

    def manifest(self, **overrides):
        data = dict(schema_version=2, features=['gtk4'], platforms={
            'linux': {'architectures': ['x86_64', 'aarch64'], 'runtime': 'package'}})
        data.update(overrides)
        (self.root / 'sqgipkg.json').write_text(json.dumps(data))

    def cli(self, command, ok=True):
        r = subprocess.run([str(SQGI), str(TOOL), command, '--target', 'appimage-all', '--json'],
                           cwd=self.root, text=True, capture_output=True, timeout=30)
        self.assertEqual(r.returncode == 0, ok, r.stdout + r.stderr)
        return json.loads(r.stdout)

    def test_package_plans_skip_runtime_build_and_development_dependencies(self):
        self.manifest(runtime={'sqgi': 'test-source-ref', 'jit': True})
        for command in ('check', 'explain'):
            data = self.cli(command)
            self.assertEqual(len(data['configurations']), 2)
            for config in data['configurations']:
                self.assertEqual(config['runtime']['package'], 'sqgi')
                self.assertFalse(config['runtime']['recipe'])
                self.assertEqual(config['runtime']['commands'], [])
            self.assertNotIn('llvm-18-dev', json.dumps(data))
            self.assertNotIn('libllvm18', json.dumps(data))

    def test_prebuilt_runtime_only_adds_llvm_for_linked_binaries(self):
        script = self.root / 'probe.nut'
        script.write_text(f'''
local M = import({json.dumps(str(ROOT / 'tools/sqgipkg_lib/build.nut'))})
class Fixture extends M.SqgiPkgBuild {{
    function linux_elf_needed(path) {{
        return path == "legacy" ? ["libLLVM.so.18.1"] : ["libc.so.6"]
    }}
}}
local p = Fixture()
foreach (paths in [["legacy", "native"], ["native", "legacy"], ["native", "native"]]) {{
    local opts = p.new_options()
    opts.linux.runtime = "package"; opts.linux.deb.download = true
    p.linux_package_runtime_dependencies(opts, paths[0], paths[1])
    if (opts.linux.deb.packages.contains("libllvm18") != paths.contains("legacy"))
        throw "LLVM selection must follow packaged ELF dependencies"
}}
''')
        subprocess.run([SQGI, script], cwd=self.root, check=True, timeout=30)

    def test_source_mode_and_top_level_alias(self):
        self.manifest(platforms={'linux': {'architectures': ['x86_64'], 'runtime': 'inherit'}},
                      runtime={'sqgi': 'test-source-ref'})
        data = self.cli('explain')['configurations'][0]
        self.assertTrue(data['runtime']['recipe'])
        self.assertTrue(data['runtime']['commands'])
        self.manifest(platforms={'linux': {'architectures': ['x86_64']}}, linux={'runtime': 'package'})
        self.assertEqual(self.cli('explain')['configurations'][0]['runtime']['package'], 'sqgi')

    def test_invalid_modes_baselines_and_jit_fail_before_fetch(self):
        for overrides in [dict(linux={'runtime': 'unknown'}),
                          dict(platforms={'linux': {'runtime': 'package', 'baseline': 'ubuntu-22.04'}}),
                          dict(runtime={'sqgi': 'test-source-ref', 'jit': False}),
                          dict(entry={'type': 'native', 'linux': 'main.nut'})]:
            with self.subTest(overrides=overrides):
                self.manifest(**overrides)
                self.cli('check', ok=False)

    @unittest.skipUnless(sys.platform.startswith('linux') and shutil.which('readelf'), 'Linux ELF tools required')
    def test_flat_and_multiarch_layouts_and_architecture_rejection(self):
        # Header-only architecture variants exercise staging, never execution.
        payload = bytearray(Path(shutil.which('true')).read_bytes())
        self.assertEqual(payload[:4], b'\x7fELF')
        for arch, machine, libdir in [('x86_64', 62, 'usr/lib/x86_64-linux-gnu'),
                                      ('aarch64', 183, 'usr/lib')]:
            with self.subTest(arch=arch):
                root = self.root / arch
                (root / 'usr/bin').mkdir(parents=True)
                (root / libdir).mkdir(parents=True)
                data = bytearray(payload)
                struct.pack_into('<H' if data[5] == 1 else '>H', data, 18, machine)
                (root / 'usr/bin/sqgi').write_bytes(data)
                (root / libdir / 'libsqgi.so.1').write_bytes(data)
                (root / 'usr/share/sqgi').mkdir(parents=True)
                (root / 'usr/share/sqgi/editor.nut').write_text('excluded')
                out = self.root / ('AppDir-' + arch)
                script = self.root / 'probe.nut'
                script.write_text(f'''
local M = import({json.dumps(str(ROOT / 'tools/sqgipkg_lib/build.nut'))})
local p = M.SqgiPkgBuild(), opts = p.new_options()
opts.appimage_arch = "{arch}"; opts.linux.runtime = "package"
opts.linux_ooblerg <- {{ root = {json.dumps(str(root))}, packages = [{{
    metadata = {{ name = "sqgi" }}, files = ["usr/share/sqgi/editor.nut"]
}}], runtime_packages = ["sqgi"] }}
p.copy_sqgi_runtime(opts, {json.dumps(str(out))})
p.stage_linux_ooblerg(opts, {json.dumps(str(out))})
opts.appimage_arch = "{'aarch64' if arch == 'x86_64' else 'x86_64'}"
local failed = false
try {{ p.copy_sqgi_runtime(opts, {json.dumps(str(out))}) }} catch (e) {{ failed = true }}
if (!failed) throw "wrong architecture accepted"
''')
                r = subprocess.run([str(SQGI), str(script)], cwd=self.root, capture_output=True, text=True, timeout=30)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertEqual((out / 'usr/bin/sqgi').read_bytes(), data)
                self.assertEqual((out / 'usr/lib/libsqgi.so.1').read_bytes(), data)
                self.assertFalse((out / 'usr/share/sqgi/editor.nut').exists())


if __name__ == '__main__':
    unittest.main()
