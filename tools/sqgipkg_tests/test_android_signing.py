"""Android preferences and debug-key selection, including the real keytool."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SQGI = Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 else ROOT / 'build/sqgi'
BACKEND = ROOT / 'tools/sqgipkg_lib/android'
PREFERENCES = ('ANDROID_USER_HOME', 'ANDROID_PREFS_ROOT', 'ANDROID_SDK_HOME')
SIGNING = ('SQGI_ANDROID_KEYSTORE', 'SQGI_ANDROID_KEY_ALIAS',
           'SQGI_ANDROID_STORE_PASSWORD', 'SQGI_ANDROID_KEY_PASSWORD')


class AndroidSigning(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='sqgi signing ')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.env = {k: v for k, v in os.environ.items() if k not in (*PREFERENCES, *SIGNING)}
        self.env.update(XDG_CACHE_HOME=str(self.root / 'cache'), XDG_CONFIG_HOME=str(self.root / 'config'))
        self.squirrel = self.root / 'probe.nut'
        self.squirrel.write_text(f'''
local S = import({json.dumps(str(BACKEND / 'signing.nut'))})
try {{
    local operation = vargv[0], java = vargv[1]
    if (operation == "prepare") {{
        S.prepare_debug_key(java)
        print(sqgi.json.stringify({{ ok = true, certificate = S.expected_certificate(java) }}) + "\\n")
    }} else {{
        local external = S.configured(operation), env = S.signing_environment(java)
        print(sqgi.json.stringify({{ ok = true, external = external,
            key = env.SQGI_ANDROID_KEYSTORE, preferences = env.ANDROID_USER_HOME }}) + "\\n")
    }}
}} catch (e) {{ print(sqgi.json.stringify({{ ok = false, error = e.tostring() }}) + "\\n") }}
''')
        self.python = self.root / 'probe.py'
        self.python.write_text(f'''
import json, sys
from pathlib import Path
sys.path.insert(0, {str(BACKEND)!r})
import signing
try:
    operation, java = sys.argv[1], Path(sys.argv[2])
    if operation == 'prepare':
        signing.prepare_debug_key(java)
        result = dict(ok=True, certificate=signing.expected_certificate(java))
    else:
        external = signing.configured(operation)
        env = signing.signing_environment(java)
        result = dict(ok=True, external=external, key=env['SQGI_ANDROID_KEYSTORE'], preferences=env['ANDROID_USER_HOME'])
except ValueError as error:
    result = dict(ok=False, error=str(error))
print(json.dumps(result))
''')

    def probe(self, backend, operation='debug', java='/unused/jdk'):
        command = [str(SQGI), str(self.squirrel)] if backend == 'squirrel' else [sys.executable, str(self.python)]
        result = subprocess.run([*command, operation, str(java)], env=self.env, cwd=self.root,
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return json.loads(result.stdout)

    def both(self, **expected):
        for backend in ('squirrel', 'python'):
            with self.subTest(backend=backend):
                result = self.probe(backend)
                for key, value in expected.items():
                    self.assertEqual(result.get(key), value, result)

    def test_default_and_relative_private_home_are_read_only(self):
        self.both(ok=True, key=str(Path.home() / '.android/debug.keystore'), external=False)
        self.env['ANDROID_USER_HOME'] = 'new preferences/../private state'
        home = self.root / 'private state'
        self.both(ok=True, preferences=str(home), key=str(home / 'debug.keystore'))
        self.assertFalse(home.exists())

    def test_consistent_legacy_variables_and_conflict(self):
        for name in ('ANDROID_PREFS_ROOT', 'ANDROID_SDK_HOME'):
            self.env[name] = str(self.root)
        home = self.root / '.android'
        self.both(ok=True, preferences=str(home))
        self.env['ANDROID_USER_HOME'] = str(home)
        self.both(ok=True, preferences=str(home))
        home.mkdir()
        self.env['ANDROID_PREFS_ROOT'] = str(home)
        for backend in ('squirrel', 'python'):
            result = self.probe(backend)
            self.assertFalse(result['ok'])
            self.assertIn('Conflicting Android preferences', result['error'])
            self.assertIn('ANDROID_PREFS_ROOT', result['error'])
            self.assertIn(str(home / '.android'), result['error'])

    def test_invalid_directories_fail_without_creating_them(self):
        for backend in ('squirrel', 'python'):
            self.env['ANDROID_SDK_HOME'] = str(self.root / 'missing')
            result = self.probe(backend)
            self.assertFalse(result['ok'])
            self.assertIn('existing parent directory', result['error'])
            self.assertFalse((self.root / 'missing').exists())
            self.env.pop('ANDROID_SDK_HOME')
            path = self.root / 'regular file'
            path.write_text('preserved')
            self.env['ANDROID_USER_HOME'] = str(path)
            result = self.probe(backend)
            self.assertFalse(result['ok'])
            self.assertIn('not a directory', result['error'])
            self.env.pop('ANDROID_USER_HOME')

    def test_explicit_key_still_wins_and_release_requires_credentials(self):
        self.env['ANDROID_USER_HOME'] = str(self.root / 'preferences')
        key = self.root / 'external key'
        key.write_bytes(b'key existence fixture')
        for backend in ('squirrel', 'python'):
            self.assertFalse(self.probe(backend, 'release')['ok'])
        self.env.update(zip(SIGNING, [str(key), 'fixture', 'fixture-password', 'fixture-password']))
        self.both(ok=True, external=True, key=str(key))
        for backend in ('squirrel', 'python'):
            self.assertTrue(self.probe(backend, 'release')['ok'])
        self.env.pop('SQGI_ANDROID_KEY_PASSWORD')
        self.both(ok=False)

    @unittest.skipUnless(shutil.which('keytool'), 'JDK keytool required')
    def test_real_private_key_is_created_once_and_reused_by_both_backends(self):
        home = self.root / 'new private home'
        self.env['ANDROID_USER_HOME'] = str(home)
        java = Path(shutil.which('keytool')).resolve().parents[1]
        first = self.probe('squirrel', 'prepare', java)
        self.assertTrue(first['ok'], first)
        key = home / 'debug.keystore'
        before = key.read_bytes()
        self.assertEqual(key.stat().st_mode & 0o777, 0o600)
        for backend in ('python', 'squirrel'):
            self.assertEqual(self.probe(backend, 'prepare', java), first)
            self.assertEqual(key.read_bytes(), before)

    def test_cli_rejects_conflicts_before_any_target_build_and_setup_reports_them(self):
        home = self.root / '.android'
        home.mkdir()
        self.env.update(ANDROID_USER_HOME=str(home), ANDROID_PREFS_ROOT=str(home))
        (self.root / 'main.nut').write_text('print("hello\\n")\n')
        (self.root / 'sqgipkg.json').write_text(json.dumps(dict(schema_version=2, target='all',
            name='Check', app_id='org.example.check', features=['gtk4'],
            platforms=dict(linux=dict(runtime='package', architectures=['x86_64', 'aarch64']),
                           windows=dict(architectures=['x86_64'], format='installer'),
                           android=dict(architectures=['arm64-v8a', 'x86_64'])),
            windows=dict(runtime='package'))))
        for command in ('check', 'build'):
            args = [SQGI, ROOT / 'tools/sqgipkg', command] + (['--json'] if command == 'check' else [])
            result = subprocess.run(args, cwd=self.root,
                                    env=self.env, capture_output=True, text=True, timeout=15)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('Conflicting Android preferences', result.stdout + result.stderr)
            self.assertFalse((self.root / 'cache').exists())
            self.assertFalse(list(self.root.glob('dist*')))
        result = subprocess.run([SQGI, ROOT / 'tools/sqgipkg', 'setup', '--platform', 'android', '--check', '--json'],
                                cwd=self.root, env=self.env, capture_output=True, text=True, timeout=15)
        checks = {c['id']: c for c in json.loads(result.stdout)['checks']}
        self.assertFalse(checks['android-user-home']['ok'])
        self.assertIn('unset ANDROID_PREFS_ROOT', checks['android-user-home']['remedy'])


if __name__ == '__main__':
    unittest.main()
