#!/usr/bin/env python3
"""Offline transport/cache regressions with real HTTP/1.1 connections."""
from contextlib import contextmanager
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
SQGI = Path(sys.argv.pop(1)).resolve()
PAYLOAD = bytes(range(256)) * 513
DIGEST = hashlib.sha256(PAYLOAD).hexdigest()


@contextmanager
def server():
    state = dict(active=0, peak=0, requests=[], peers=set())
    lock = threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        protocol_version = 'HTTP/1.1'

        def log_message(self, *args):
            pass

        def do_GET(self):
            with lock:
                state['requests'].append(self.path)
                state['peers'].add(self.client_address)
                state['active'] += 1
                state['peak'] = max(state['peak'], state['active'])
            try:
                if self.path.startswith('/slow'):
                    time.sleep(0.08)
                if self.path == '/error':
                    self.send_error(500)
                    return
                if self.path == '/redirect':
                    self.send_response(302)
                    self.send_header('Location', '/ok')
                    self.send_header('Content-Length', '0')
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header('Content-Length', str(len(PAYLOAD)))
                self.end_headers()
                self.wfile.write(PAYLOAD[:100] if self.path == '/partial' else PAYLOAD)
                self.wfile.flush()
                if self.path == '/partial':
                    self.close_connection = True
            finally:
                with lock:
                    state['active'] -= 1

    http = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    thread = threading.Thread(target=http.serve_forever, daemon=True)
    thread.start()
    try:
        yield f'http://127.0.0.1:{http.server_port}', state
    finally:
        http.shutdown()
        http.server_close()
        thread.join()


class Downloads(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='sqgipkg downloads ')
        self.root = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def run_script(self, body, jobs='6'):
        script = self.root / 'probe.nut'
        script.write_text('local M = import(' + json.dumps(str(ROOT / 'tools/sqgipkg_lib/linux_deps.nut')) + ')\n' + body)
        result = subprocess.run([str(SQGI), str(script)], cwd=self.root,
                                env=dict(os.environ, SQGIPKG_DOWNLOAD_JOBS=jobs),
                                capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_sync_connection_reuse(self):
        with server() as (url, state):
            self.run_script(f'''
local p = M.SqgiPkgLinuxDeps()
p.download_file({json.dumps(url + '/ok')}, "first", "first")
p.download_file({json.dumps(url + '/ok')}, "second", "second")
''')
            self.assertEqual(len(state['requests']), 2)
            self.assertEqual(len(state['peers']), 1)

    def test_bounded_parallel_streaming_and_redirect(self):
        with server() as (url, state):
            items = [dict(url=url + ('/redirect' if i == 12 else f'/slow/{i}'),
                          dest=f'files/{i}', description=f'archive {i}', sha256=DIGEST) for i in range(13)]
            self.run_script('local p = M.SqgiPkgLinuxDeps(); p.download_files(sqgi.json.parse(' + json.dumps(json.dumps(items)) + '))')
            self.assertGreaterEqual(state['peak'], 2)
            self.assertLessEqual(state['peak'], 6)
            self.assertLessEqual(len(state['peers']), 6)
        for i in range(13):
            self.assertEqual((self.root / f'files/{i}').read_bytes(), PAYLOAD)
        self.assertFalse(list(self.root.rglob('*.download')))

    def test_failures_drain_and_preserve_existing_cache(self):
        for suffix, digest in [('/error', DIGEST), ('/partial', DIGEST), ('/ok', '0' * 64)]:
            with self.subTest(suffix=suffix), server() as (url, state):
                (self.root / 'old').write_bytes(b'keep me')
                items = [dict(url=url + suffix, dest='old', description='bad', sha256=digest),
                         dict(url=url + '/slow/good', dest='good', description='good', sha256=DIGEST)]
                self.run_script('''local p = M.SqgiPkgLinuxDeps(), failed = false
try { p.download_files(sqgi.json.parse(''' + json.dumps(json.dumps(items)) + ''')) } catch (e) { failed = true }
if (!failed) throw "failure was ignored"
''')
                self.assertEqual(state['active'], 0)
                self.assertIn(suffix, state['requests'])
                self.assertEqual((self.root / 'old').read_bytes(), b'keep me')
                self.assertFalse(list(self.root.rglob('*.download')))

    def test_shared_cache_and_refresh_once(self):
        with server() as (url, state):
            self.run_script(f'''
class Fixture extends M.SqgiPkgLinuxDeps {{
    function linux_deb_archive_metadata(opts, name) {{
        return {{ architecture = "all", basename = "fixture_1_all.deb", download_package = "fixture",
            download_url = {json.dumps(url + '/ok')}, sha256 = "{DIGEST}" }}
    }}
}}
local p = Fixture(), opts = p.new_options()
opts.linux.deb.package_cache = "cache"; opts.appimage_arch = "x86_64"; opts.write_lock = true
p.prefetch_linux_debs(opts, ["fixture:amd64", "alias:amd64"])
local first = p.linux_download_deb(opts, "fixture:amd64")
opts.appimage_arch = "aarch64"
p.prefetch_linux_debs(opts, ["fixture:arm64"])
if (p.linux_download_deb(opts, "fixture:arm64") != first) throw "all cache not shared"
opts.linux.deb.refresh = true
p.prefetch_linux_debs(opts, ["fixture:arm64"])
p.linux_download_deb(opts, "fixture:arm64")
p.linux_download_deb(opts, "fixture:arm64")
''')
            self.assertEqual(state['requests'], ['/ok', '/ok'])
            self.assertEqual((self.root / 'cache/all/fixture_1_all.deb').read_bytes(), PAYLOAD)

    def test_legacy_cache_migration_and_locked_corruption(self):
        legacy = self.root / 'cache/amd64/fixture_1_all.deb'
        legacy.parent.mkdir(parents=True)
        legacy.write_bytes(PAYLOAD)
        with server() as (url, state):
            self.run_script(f'''
local p = M.SqgiPkgLinuxDeps(), opts = p.new_options()
opts.linux.deb.package_cache = "cache"; opts.appimage_arch = "aarch64"; opts.locked = true
p.locked_inputs = {{ ["deb:fixture:arm64"] = {{ sha256 = "{DIGEST}", metadata = {{
    architecture = "all", basename = "fixture_1_all.deb", download_package = "fixture",
    download_url = {json.dumps(url + '/ok')} }} }} }}
local path = p.linux_download_deb(opts, "fixture:arm64")
p.write_file(path, "corrupt")
local failed = false
try {{ p.linux_download_deb(opts, "fixture:arm64") }} catch (e) {{ failed = true }}
if (!failed) throw "locked cache corruption ignored"
''')
            self.assertEqual(state['requests'], [])

    def test_jobs_limit_and_invalid_values(self):
        with server() as (url, state):
            items = [dict(url=url + f'/slow/{i}', dest=f'one/{i}', description='single') for i in range(3)]
            self.run_script('local p = M.SqgiPkgLinuxDeps(); p.download_files(sqgi.json.parse(' + json.dumps(json.dumps(items)) + '))', jobs='1')
            self.assertEqual(state['peak'], 1)
        for value in ('0', '-1', '33', 'lots'):
            self.run_script('local p = M.SqgiPkgLinuxDeps(), failed=false; try { p.download_jobs() } catch (e) { failed=true }; if (!failed) throw "invalid jobs accepted"', jobs=value)


if __name__ == '__main__':
    unittest.main()
