#!/usr/bin/env python3
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SQGI = pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else ROOT / "build" / "sqgi"
SQGIPKG3 = ROOT / "tools" / "sqgipkg3"
SCHEMA = ROOT / "tools" / "sqgipkg3.schema.json"


class SqgiPkg3Tests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="sqgipkg3-test-")
        self.root = pathlib.Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def run3(self, *args, cwd=None, ok=True):
        proc = subprocess.run(
            [str(SQGI), str(SQGIPKG3), *args],
            cwd=cwd or self.root,
            capture_output=True,
            text=True,
            timeout=30,
        )
        if ok:
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        else:
            self.assertNotEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        return proc.stdout

    def test_installed_squirrel_module(self):
        share = self.root / "installed modules"
        lib = share / "fruit"
        lib.mkdir(parents=True)
        (lib / "fruit.nut").write_text('return import("private" + ".nut")')
        (lib / "private.nut").write_text('return {answer = 42}')
        (lib / "unrelated.txt").write_text("exclude")
        (self.root / "main.nut").write_text(
            'local a = import("fruit.nut")\n'
            'assert(a == import("fruit.nut"))\nprint(a.answer)')
        manifest = dict(schema_version=3, name="Demo", id="org.example.demo",
                        entry="main.nut", modules=["fruit"])
        (self.root / "sqgipkg.json").write_text(json.dumps(manifest))
        env = dict(os.environ, SQGI_APP_SHARE=str(share))

        def runtime(*args, root=share, ok=True):
            result = subprocess.run([SQGI, *args], cwd=self.root,
                                    env=dict(env, SQGI_APP_SHARE=str(root)),
                                    capture_output=True, text=True, timeout=20)
            self.assertEqual(result.returncode == 0, ok, result.stdout + result.stderr)
            return result.stdout.strip()

        self.assertEqual(runtime("main.nut"), "42")
        runtime("-e", 'import("./fruit.nut")', ok=False)
        out = runtime(SQGIPKG3, "explain", "-p", "windows", "--json")
        self.assertEqual(json.loads(out)["configurations"][0]["modules"], ["fruit"])
        # Use the same staging method as a real build, without a platform SDK.
        stage = self.root / "stage.nut"
        stage.write_text('local R = import(' + json.dumps((ROOT / "tools/sqgipkg3_lib/resolve.nut").as_posix()) + ')\n'
                         'local e = R.create_engine()\n'
                         'local options = R.resolve(e, R.load_manifest(e, "sqgipkg.json"), {flags={platform="windows"}, command="build"})\n'
                         'e.stage_app_scripts(options, "output", {})\n')
        runtime(stage)
        app = self.root / "output/share/sqgi/app"
        self.assertEqual(sorted(f.name for f in (app / "fruit").iterdir()), ["fruit.nut", "private.nut"])
        for name in ("fruit", "private"):
            self.assertEqual((app / "fruit" / (name + ".nut")).read_bytes()[:2], b"\xfa\xfa")
        share.rename(self.root / "removed")
        self.assertEqual(runtime(app / "main.cnut", root=app), "42")
        runtime(SQGIPKG3, "check", ok=False)

    def test_entry_directory_survives_chdir(self):
        app = self.root / "app"
        app.mkdir()
        (app / "entry.nut").write_text('''
local GLib = import("GLib")
local before = import("system").paths.current
assert(GLib.chdir("other") == 0)
local paths = import("system").paths
assert(paths.current != before)
assert(paths.script_dir == GLib.build_filenamev([before, "app"]))
// Relative imports retain their existing working-directory precedence.
assert(import("sibling.nut") == "from cwd")
assert(import(GLib.build_filenamev([paths.script_dir, "sibling.nut"])) == "from app")
''')
        (app / "sibling.nut").write_text('return "from app"')
        (self.root / "other").mkdir()
        (self.root / "other/sibling.nut").write_text('return "from cwd"')
        env = dict(os.environ, SQGI_APP_SHARE=str(app))
        subprocess.run([SQGI, "app/entry.nut"], cwd=self.root, env=env, check=True, timeout=10)
        subprocess.run([SQGI, "-e", 'assert(import("system").paths.script_dir == null)'],
                       cwd=self.root, env=env, check=True, timeout=10)
        # An explicit relative CLI filename must not fall back to the app share.
        missing = subprocess.run([SQGI, "sibling.nut"], cwd=self.root, env=env,
                                 capture_output=True, timeout=10)
        self.assertNotEqual(missing.returncode, 0)
        self.assertIn(b"failed to load script", missing.stderr)

    @unittest.skipUnless(sys.platform.startswith("linux") or os.name == "nt", "desktop CLI")
    def test_sibling_worker_after_import(self):
        share = self.root / "installed modules"
        nested = share / "fruit/private"
        nested.mkdir(parents=True)
        (share / "fruit/fruit.nut").write_text('''
local dir = import("system").paths.script_dir
local start = import("./private/parent.nut")
assert(import("system").paths.script_dir == dir)
return start
''')
        (nested / "parent.nut").write_text('''
local paths = import("system").paths
local GLib = import("GLib"), Gio = import("Gio")
local worker = GLib.build_filenamev([paths.script_dir, "worker.nut"])
local source = getstackinfos(1).src
assert(source == __FILE__)
return function() {
    local active = import("system").paths
    assert(active.script_dir == null && active.executable == paths.executable)
    local child = Gio.Subprocess.new([paths.executable, worker, source],
        Gio.SubprocessFlags.stdout_pipe)
    local output = child.communicate_utf8(null, null)
    assert(child.get_successful())
    return output[0]
}
''')
        (nested / "worker.nut").write_text('''
local paths = import("system").paths
assert(import("GLib").file_set_contents("relative file", "child"))
print(sqgi.json.stringify([paths.executable, paths.script_dir, paths.current,
    vargv[0], __FILE__]))
''')
        (self.root / "main.nut").write_text('''
local paths = import("system").paths
local start = import("fruit.nut")
assert(import("system").paths.script_dir == paths.script_dir)
assert(start == import("fruit.nut"))
local thread = newthread(start)
print(thread.call())
assert(import("system").paths.current == paths.current)
''')
        (self.root / "sqgipkg.json").write_text(json.dumps(dict(
            schema_version=3, name="Demo", id="org.example.demo",
            entry="main.nut", modules=["fruit"])))
        stage = self.root / "stage.nut"
        stage.write_text(f'''
local R = import({json.dumps((ROOT / "tools/sqgipkg3_lib/resolve.nut").as_posix())})
local e = R.create_engine()
local opts = R.resolve(e, R.load_manifest(e, "sqgipkg.json"),
    {{flags={{platform=vargv[0]}}, command="build"}})
e.stage_app_scripts(opts, vargv[0], {{}})
''')
        cwd = self.root / "launch here"
        (cwd / "fruit/private").mkdir(parents=True)
        for name in ("worker.nut", "fruit/private/worker.nut"):
            (cwd / name).write_text('throw "wrong worker"')
        env = dict(os.environ, SQGI_APP_SHARE=str(share))
        layouts = {"windows": "share/sqgi/app"}
        if sys.platform.startswith("linux"):
            layouts["linux"] = "usr/share/sqgi/app"
        for platform, prefix in layouts.items():
            subprocess.run([SQGI, stage, platform], cwd=self.root, env=env, check=True, timeout=15)
            (self.root / platform / prefix).rename(self.root / ("moved " + platform))
        # Native Windows test builds may require DLLs from the original PATH.
        if os.name != "nt":
            env["PATH"] = str(cwd)
        for mode in ("source", *layouts):
            with self.subTest(mode=mode):
                app = share if mode == "source" else self.root / ("moved " + mode)
                main = self.root / "main.nut" if mode == "source" else app / "main.cnut"
                if mode != "source":
                    self.assertEqual((app / "fruit/private/worker.nut").read_bytes()[:2], b"\xfa\xfa")
                result = subprocess.run([SQGI, os.path.relpath(main, cwd)], cwd=cwd,
                    env=dict(env, SQGI_APP_SHARE=str(app), SQGI="wrong-runner"),
                    text=True, capture_output=True, timeout=15)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                exe, folder, current, parent, worker = json.loads(result.stdout)
                self.assertEqual(pathlib.Path(exe), SQGI)
                self.assertEqual(pathlib.Path(folder), app / "fruit/private")
                self.assertEqual(pathlib.Path(current), cwd)
                self.assertEqual((cwd / "relative file").read_text(), "child")
                (cwd / "relative file").unlink()
                if mode == "source":
                    share.rename(self.root / "removed")
                else:
                    self.assertEqual((parent, worker), ("fruit/private/parent.nut", "fruit/private/worker.nut"))

    def test_module_declarations(self):
        for modules in ("demo", ["../demo"], ["fruit.nut"], ["fruit", "Fruit"], [1]):
            manifest = dict(schema_version=3, name="Test", id="org.example.test",
                            entry="main.nut", modules=modules)
            (self.root / "sqgipkg.json").write_text(json.dumps(manifest))
            result = json.loads(self.run3("explain", "--json", ok=False))
            self.assertEqual(result["diagnostics"][0]["path"][0], "modules")

    def test_documented_example_plans(self):
        examples = ROOT / "docs" / "packaging" / "examples"
        for app, platform, target, arches in [
            ("hello", "linux", "appimage", ["x86_64", "aarch64"]),
            ("hello", "windows", "win-dir", ["x86_64"]),
            ("window", "linux", "appimage", ["x86_64", "aarch64"]),
            ("window", "windows", "win-nsis", ["x86_64"]),
            ("window", "android", "android-apk", ["arm64-v8a", "x86_64"]),
            ("postcard", "linux", "appimage", ["x86_64", "aarch64"]),
            ("postcard", "windows", "win-dir", ["x86_64"]),
            ("postcard", "android", "android-apk", ["arm64-v8a", "x86_64"]),
        ]:
            with self.subTest(app=app, platform=platform):
                plan = json.loads(self.run3("explain", "-p", platform, "--json",
                                            cwd=examples / app))
                self.assertTrue(plan["ok"])
                configs = plan["configurations"]
                self.assertCountEqual([(c["target"], c["architecture"]) for c in configs],
                                      [(target, arch) for arch in arches])
                for config in configs:
                    self.assertTrue(pathlib.Path(config["entry"]).is_file())

    @unittest.skipUnless(sys.platform.startswith("linux"), "preview runs /proc/self/exe")
    def test_preview_uses_staged_assets_and_overrides_packager_paths(self):
        project = self.root / "postcard example"
        shutil.copytree(ROOT / "docs" / "packaging" / "examples" / "postcard", project)
        (project / "images" / "draft-banner.svg").write_text("excluded")
        (project / "images" / "notes.txt").write_text("not included")
        # Exercise the documented manifest without requiring a graphical display.
        (project / "src" / "main.nut").write_text("""
local GLib = import("GLib")
local paths = import("system").paths
assert(paths.app_share == GLib.get_current_dir())
assert(paths.app_resources == paths.app_share)
local labels = sqgi.json.parse(GLib.file_get_contents(paths.app_share + "/i18n/labels.json"))
assert(labels.fr.greeting == "Bonjour !")
foreach (name in ["images/sunrise.svg", "styles/postcard.css"])
    assert(GLib.file_test(paths.app_share + "/" + name, GLib.FileTest.is_regular))
foreach (name in ["images/draft-banner.svg", "images/notes.txt"])
    assert(!GLib.file_test(paths.app_share + "/" + name, GLib.FileTest.exists))
""")
        # The installed CLI wrapper sets its own SQGI_APP_SHARE.
        env = dict(os.environ, SQGI_APP_SHARE=str(self.root), SQGI_APP_RESOURCES=str(self.root))
        proc = subprocess.run([SQGI, SQGIPKG3, "preview", "-p", "android"], cwd=project,
                              env=env, capture_output=True, text=True, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_schema_json_is_valid(self):
        doc = json.loads(SCHEMA.read_text())
        self.assertEqual(doc["properties"]["schema_version"]["const"], 3)

    def test_help_and_cli_validation(self):
        out = self.run3("--help")
        self.assertIn("Usage: sqgipkg3", out)
        self.assertIn("migrate", out)
        self.assertIn("--offline", out)
        # Unknown flag rejected
        err = self.run3("check", "--no-such-flag", ok=False)
        self.assertIn("unknown option", err)
        # Command-scoped flag rejected on wrong command
        err = self.run3("build", "--headless", ok=False)
        self.assertIn("only valid for: emulator", err)
        # Invalid platform rejected
        err = self.run3("check", "--platform", "freebsd", ok=False)
        self.assertIn("linux, windows, or android", err)

    def test_init_all_templates_and_no_overwrite(self):
        for tmpl in ("minimal", "gtk4", "multiplatform", "native"):
            d = self.root / tmpl
            d.mkdir()
            self.run3("init", tmpl, cwd=d)
            doc = json.loads((d / "sqgipkg.json").read_text())
            self.assertEqual(doc["schema_version"], 3)
            self.assertIn("name", doc)
            self.assertIn("id", doc)
            self.assertIn("entry", doc)
            # Refuses to overwrite existing manifest
            err = self.run3("init", tmpl, cwd=d, ok=False)
            self.assertIn("already exists", err)

    def test_strict_schema_rejects_v2_and_unknown_fields(self):
        (self.root / "main.nut").write_text('print("hi\\n")\n')
        # v2 rejected with migrate hint
        (self.root / "sqgipkg.json").write_text(json.dumps({
            "schema_version": 2, "name": "Demo", "app_id": "org.example.demo", "entry": "main.nut"
        }))
        out = self.run3("explain", "--json", ok=False)
        data = json.loads(out)
        self.assertFalse(data["ok"])
        self.assertIn("sqgipkg3 migrate", data["diagnostics"][0]["message"])

        # Unknown v1/v2 synonym rejected
        (self.root / "sqgipkg.json").write_text(json.dumps({
            "schema_version": 3, "name": "Demo", "id": "org.example.demo",
            "entry": "main.nut", "linux_arches": ["x86_64"]
        }))
        out = self.run3("explain", "--json", ok=False)
        data = json.loads(out)
        self.assertFalse(data["ok"])
        self.assertIn("unknown field: linux_arches", data["diagnostics"][0]["message"])

        # Invalid reverse-DNS id rejected
        (self.root / "sqgipkg.json").write_text(json.dumps({
            "schema_version": 3, "name": "Demo", "id": "not-reverse-dns", "entry": "main.nut"
        }))
        out = self.run3("explain", "--json", ok=False)
        data = json.loads(out)
        self.assertFalse(data["ok"])
        self.assertEqual(data["diagnostics"][0]["path"], ["id"])

    def test_minimal_manifest_explain_and_auto_detection(self):
        src = self.root / "src"
        src.mkdir()
        (src / "main.nut").write_text('local Gtk = import("Gtk")\n')
        (self.root / "sqgipkg.json").write_text(json.dumps({
            "schema_version": 3,
            "name": "Minimal",
            "id": "org.example.minimal",
            "entry": "src/main.nut",
        }))
        out = self.run3("explain", "--json")
        data = json.loads(out)
        self.assertTrue(data["ok"])
        self.assertEqual(data["schema_version"], 3)
        self.assertEqual(data["platform"], "linux")
        cfg = data["configurations"][0]
        self.assertEqual(cfg["target"], "appimage")
        self.assertEqual(cfg["runtime"]["package"], "sqgi")

    def test_source_runtime_compilers_follow_target(self):
        (self.root / "main.nut").write_text('print("hello")\n')
        manifest = {
            "schema_version": 3,
            "name": "Runtime",
            "id": "org.example.runtime",
            "entry": "main.nut",
            "runtime": {"source": str(ROOT)},
            "targets": {"linux": {"arches": ["x86_64", "aarch64"]}, "windows": {"format": "dir"}},
        }
        for platform, arch in (("linux", "x86_64"), ("linux", "aarch64"), ("windows", "x86_64")):
            for enabled in (True, False):
                with self.subTest(platform=platform, arch=arch, enabled=enabled):
                    if not enabled:
                        manifest["runtime"]["jit"] = False
                    else:
                        manifest["runtime"].pop("jit", None)
                    (self.root / "sqgipkg.json").write_text(json.dumps(manifest))
                    plan = json.loads(self.run3("explain", "--json", "--platform", platform, "--arch", arch))
                    command = plan["configurations"][0]["runtime"]["commands"][0]
                    self.assertIn("-DSQGI_BYTECODE_JIT_BACKEND=AUTO", command)
                    self.assertIn("-DSQ_ENABLE_JIT=" + ("ON" if enabled else "OFF"), command)
                    self.assertIn("-DSQGI_ENABLE_KERNELS=ON", command)
                    self.assertIn("-DSQGI_KERNEL_BACKEND=NATIVE", command)

    def test_android_runtime_compilers(self):
        (self.root / "main.nut").write_text('print("hello")\n')
        android = {"arches": ["arm64-v8a", "x86_64"]}
        manifest = dict(schema_version=3, name="Runtime", id="org.example.runtime",
                        entry="main.nut", targets={"android": android})

        def run(command="explain", ok=True):
            (self.root / "sqgipkg.json").write_text(json.dumps(manifest))
            return json.loads(self.run3(command, "--json", ok=ok))

        android["compiler"] = "native"
        error = run(ok=False)["diagnostics"][0]
        self.assertIn("runtime.source", error["message"])
        self.assertEqual(error["path"], ["targets", "android", "compiler"])
        manifest["runtime"] = {"jit": True}
        self.assertIn("runtime.source", run(ok=False)["diagnostics"][0]["message"])
        manifest["runtime"]["source"] = str(ROOT)
        android["compiler"] = "none"
        error = run(ok=False)["diagnostics"][0]
        self.assertIn("native", error["message"])
        self.assertEqual(error["path"], ["runtime", "jit"])
        android["sdk"] = "pinned-release"
        for compiler in ("native", "llvm"):
            android["compiler"] = compiler
            for enabled in (True, False):
                manifest["runtime"]["jit"] = enabled
                for command in ("check", "explain"):
                    result = run(command)
                    warnings = [d for d in result["diagnostics"] if d["code"] == "deprecated"]
                    self.assertEqual(bool(warnings), compiler == "llvm")
                    for warning in warnings:
                        self.assertEqual(warning["path"], ["targets", "android", "compiler"])
                    self.assertEqual(len(result["configurations"]), 2)
                    for cfg in result["configurations"]:
                        self.assertEqual(cfg["android"]["sdk"], "pinned-release")
                        self.assertEqual(cfg["runtime"]["requested"],
                                         dict(backend=compiler.upper(), jit=enabled, kernels=True))
                        self.assertEqual("compiler-llvm18" in cfg["packages"], compiler == "llvm")

    def test_single_target_auto_selects_platform(self):
        (self.root / "main.nut").write_text('print("win\\n")\n')
        (self.root / "sqgipkg.json").write_text(json.dumps({
            "schema_version": 3,
            "name": "WinOnly",
            "id": "org.example.winonly",
            "entry": "main.nut",
            "targets": {
                "windows": { "format": "dir" }
            }
        }))
        data = json.loads(self.run3("explain", "--json"))
        self.assertTrue(data["ok"])
        self.assertEqual(data["platform"], "windows")
        self.assertEqual(data["configurations"][0]["target"], "win-dir")

    def test_assets_flags_and_android_explain(self):
        (self.root / "src").mkdir()
        (self.root / "src" / "main.nut").write_text('print("app\\n")\n')
        (self.root / "assets").mkdir()
        (self.root / "assets" / "logo.txt").write_text("logo\n")
        (self.root / "sqgipkg.json").write_text(json.dumps({
            "schema_version": 3,
            "name": "Multi",
            "id": "org.example.multi",
            "version": "2.3.4",
            "entry": "src/main.nut",
            "assets": [
                "assets/logo.txt",
                { "from": "assets", "to": "data", "include": ["*.txt"] }
            ],
            "targets": {
                "linux": { "arches": ["x86_64", "aarch64"] },
                "windows": { "format": "installer" },
                "android": { "arches": ["arm64-v8a", "x86_64"], "format": "aab", "min_sdk": 31 }
            }
        }))
        # Linux multi-arch explain
        linux = json.loads(self.run3("explain", "--platform", "linux", "--json"))
        self.assertEqual(len(linux["configurations"]), 2)
        # Single arch filter
        linux_arm = json.loads(self.run3("explain", "-p", "linux", "-a", "aarch64", "--offline", "--json"))
        self.assertEqual(len(linux_arm["configurations"]), 1)
        self.assertEqual(linux_arm["configurations"][0]["architecture"], "aarch64")
        # Android explain with --release
        android = json.loads(self.run3("explain", "-p", "android", "--release", "--json"))
        self.assertEqual(android["platform"], "android")
        self.assertEqual(android["configurations"][0]["target"], "android-aab")

    def test_migrate_v2_to_v3_and_check(self):
        (self.root / "src").mkdir()
        (self.root / "src" / "main.nut").write_text('print("migrated\\n")\n')
        (self.root / "data").mkdir()
        (self.root / "data" / "info.txt").write_text("ok\n")
        v2 = {
            "schema_version": 2,
            "name": "Legacy App",
            "app_id": "org.example.legacy",
            "entry": { "type": "sqgi", "path": "src/main.nut", "source_root": "src" },
            "features": ["gtk4"],
            "gtk_prefer_dark": True,
            "desktop_categories": "Utility;Development;",
            "files": [{ "from": "data", "to": "usr/share/sqgi/app/data", "include": ["*.txt"] }],
            "linux": { "deb": { "suite": "noble" }, "ooblerg_packages": ["gtk4"] },
            "windows": {
                "nsis_options": { "version": "1.5.0", "side_by_side": True }
            },
            "platforms": {
                "linux": { "architectures": ["x86_64"] },
                "windows": { "format": "directory" },
                "android": { "architectures": ["arm64-v8a"], "min_sdk": 31 }
            }
        }
        (self.root / "sqgipkg.json").write_text(json.dumps(v2, indent=2))
        # Dry-run migrate to stdout
        migrated = json.loads(self.run3("migrate"))
        self.assertEqual(migrated["schema_version"], 3)
        self.assertEqual(migrated["id"], "org.example.legacy")
        self.assertEqual(migrated["version"], "1.5.0")
        self.assertEqual(migrated["gtk"]["dark"], True)
        self.assertEqual(migrated["targets"]["linux"]["desktop"]["categories"], ["Utility", "Development"])
        self.assertEqual(migrated["targets"]["windows"]["format"], "dir")
        self.assertEqual(migrated["targets"]["windows"]["installer"]["side_by_side"], True)
        self.assertEqual(migrated["targets"]["android"]["arches"], ["arm64-v8a"])

        # In-place migrate with --write, then verify explain --json succeeds on the migrated file
        self.run3("migrate", "--write")
        after = json.loads(self.run3("explain", "-p", "linux", "--json"))
        self.assertTrue(after["ok"])

    def test_clean_removes_dist_and_build(self):
        (self.root / "main.nut").write_text('print("x\\n")\n')
        (self.root / "sqgipkg.json").write_text(json.dumps({
            "schema_version": 3, "name": "Clean", "id": "org.example.clean", "entry": "main.nut"
        }))
        for d in ("dist", "dist-linux", "dist-windows", "dist-android", "build"):
            (self.root / d).mkdir()
            (self.root / d / "dummy").write_text("x")
        self.run3("clean")
        for d in ("dist", "dist-linux", "dist-windows", "dist-android", "build"):
            self.assertFalse((self.root / d).exists(), f"{d} was not cleaned")

    def test_setup_check_json(self):
        proc = subprocess.run(
            [str(SQGI), str(SQGIPKG3), "setup", "--check", "--json"],
            cwd=self.root,
            capture_output=True,
            text=True,
            timeout=30,
        )
        # May return 0 or 1 depending on host Android SDK, but stdout MUST be pure valid JSON
        data = json.loads(proc.stdout)
        self.assertIn("checks", data)
        self.assertIn("ok", data)

    def test_android_only_native_and_extra_namespaces(self):
        (self.root / "src").mkdir()
        (self.root / "src" / "main.nut").write_text('local Gtk = import("Gtk")\n')
        (self.root / "native_lib").mkdir()
        (self.root / "sqgipkg.json").write_text(json.dumps({
            "schema_version": 3,
            "name": "AndroidNative",
            "id": "org.example.andnat",
            "entry": "src/main.nut",
            "features": ["adwaita", "svg", "gee", "gtksourceview5", "gstreamer"],
            "native": [
                {
                    "name": "shared_lib",
                    "dir": "native_lib",
                    "packages": { "linux": "shared", "windows": "shared", "android": "shared" }
                },
                {
                    "name": "worker_pkg",
                    "platforms": ["android"],
                    "packages": { "android": "extras-worker" },
                    "gi": { "namespace": "Worker", "version": "1.0", "library": "worker", "strategy": "target" }
                }
            ],
            "targets": {
                "linux": { "arches": ["x86_64"], "build_packages": ["libfoo-dev"] },
                "windows": { "format": "dir" },
                "android": { "arches": ["arm64-v8a"], "namespaces": ["GstApp-1.0"] }
            }
        }))
        # Linux explain must NOT include Android-only worker_pkg, and MUST include librsvg2-common + adwaita
        linux = json.loads(self.run3("explain", "-p", "linux", "--json"))
        self.assertTrue(linux["ok"])
        lcfg = linux["configurations"][0]
        self.assertIn("librsvg2-common", lcfg["packages"])
        self.assertIn("libadwaita-1-0", lcfg["packages"])
        # Windows explain must NOT include Android-only worker_pkg, and MUST include librsvg + libadwaita
        win = json.loads(self.run3("explain", "-p", "windows", "--json"))
        self.assertTrue(win["ok"])
        wcfg = win["configurations"][0]
        self.assertIn("librsvg", wcfg["packages"])
        self.assertIn("libadwaita", wcfg["packages"])
        self.assertIn("adwaita-icon-theme", wcfg["packages"])
        self.assertIn("gsettings-desktop-schemas", wcfg["packages"])
        self.assertIn("libgee", wcfg["packages"])
        self.assertIn("gtksourceview5", wcfg["packages"])
        # Android explain MUST include GstApp-1.0 namespace, media-librsvg, extras-libgee, extras-gtksourceview5
        android = json.loads(self.run3("explain", "-p", "android", "--json"))
        self.assertTrue(android["ok"])
        acfg = android["configurations"][0]
        self.assertEqual(acfg["android"]["sdk"], "noble-android-r11")
        self.assertIn("GstApp-1.0", acfg["android"]["namespaces"])
        self.assertIn("media-librsvg", acfg["android"]["packages"])
        self.assertIn("extras-libgee", acfg["android"]["packages"])
        self.assertIn("extras-gtksourceview5", acfg["android"]["packages"])
        self.assertNotIn("libadwaita", acfg["android"]["packages"])

    def test_migrate_preserves_android_native_and_namespaces(self):
        (self.root / "src").mkdir()
        (self.root / "src" / "main.nut").write_text('print("ok\\n")\n')
        (self.root / "lib").mkdir()
        v2 = {
            "schema_version": 2,
            "name": "MigrateAndroid",
            "app_id": "org.example.migand",
            "entry": "src/main.nut",
            "native": [{ "name": "sensor", "dir": "lib", "build_system": "meson" }],
            "platforms": {
                "android": {
                    "architectures": ["arm64-v8a"],
                    "namespaces": ["GstApp-1.0"],
                    "native": [
                        { "name": "sensor", "android_package": "extras-sensor" },
                        {
                            "name": "worker",
                            "android_package": "extras-worker",
                            "gi": { "namespace": "Worker", "version": "1.0", "library": "worker", "strategy": "target" }
                        }
                    ]
                }
            }
        }
        (self.root / "sqgipkg.json").write_text(json.dumps(v2))
        migrated = json.loads(self.run3("migrate"))
        self.assertEqual(migrated["targets"]["android"]["namespaces"], ["GstApp-1.0"])
        by_name = {p["name"]: p for p in migrated["native"]}
        self.assertEqual(by_name["sensor"]["packages"]["android"], "extras-sensor")
        self.assertEqual(by_name["worker"]["platforms"], ["android"])
        self.assertEqual(by_name["worker"]["packages"]["android"], "extras-worker")
        self.assertEqual(by_name["worker"]["gi"]["namespace"], "Worker")

    def test_host_tools_preflight_in_check(self):
        (self.root / "main.nut").write_text('print("ok\\n")\n')
        (self.root / "native_app").mkdir()
        (self.root / "sqgipkg.json").write_text(json.dumps({
            "schema_version": 3,
            "name": "HostToolTest",
            "id": "org.example.hosttool",
            "entry": { "type": "native", "project": "app", "executable": "app" },
            "native": [{
                "name": "app",
                "dir": "native_app",
                "host_tools": ["definitely-not-a-real-host-tool-xyz"]
            }],
            "targets": { "linux": { "arches": ["x86_64"] } }
        }))
        out = self.run3("check", "--json", ok=False)
        data = json.loads(out)
        self.assertFalse(data["ok"])
        self.assertTrue(any("definitely-not-a-real-host-tool-xyz" in d["message"] for d in data["diagnostics"]))

    def test_appimage_icon(self):
        if not sys.platform.startswith("linux"):
            self.skipTest("AppImage staging runs on Linux")
        # Exercise the v3 engine without fetching any dependency packages.
        resolver = json.dumps(str(ROOT / "tools/sqgipkg3_lib/resolve.nut"))
        svg = self.root / "logo.svg"
        svg.write_text('<svg xmlns="http://www.w3.org/2000/svg" width="80" height="40">'
                       '<rect width="80" height="40" fill="blue"/></svg>')
        for icon, expected_size in [("", (256, 256)), (str(svg), (256, 128))]:
            with self.subTest(icon=icon):
                appdir = pathlib.Path(tempfile.mkdtemp(dir=self.root))
                script = (f'local engine = import({resolver}).create_engine()\n'
                          f'engine.write_icon({json.dumps(str(appdir))}, "sample", {json.dumps(icon)})')
                proc = subprocess.run([str(SQGI), "-e", script], capture_output=True, text=True)
                self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
                data = (appdir / "sample.png").read_bytes()
                self.assertEqual(data[:8], b"\x89PNG\r\n\x1a\n")
                self.assertEqual(tuple(int.from_bytes(data[i:i+4], "big") for i in (16, 20)), expected_size)
                self.assertTrue((appdir / "usr/share/icons/hicolor/scalable/apps/sample.svg").is_file())

    def test_check_with_assets(self):
        (self.root / "src").mkdir()
        (self.root / "src" / "main.nut").write_text('print("ok\\n")\n')
        (self.root / "assets").mkdir()
        (self.root / "assets" / "model.json").write_text('{"ok": true}\n')
        (self.root / "sqgipkg.json").write_text(json.dumps({
            "schema_version": 3,
            "name": "AssetCheckTest",
            "id": "org.example.assetcheck",
            "entry": "src/main.nut",
            "assets": ["assets"],
            "targets": { "linux": { "arches": ["x86_64"] } }
        }))
        out = self.run3("check", "--json")
        data = json.loads(out)
        self.assertTrue(data["ok"])
        self.assertTrue(any("model.json" in d.get("message", "") for d in data["diagnostics"]))


if __name__ == "__main__":
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(SqgiPkg3Tests)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    sys.exit(0 if result.wasSuccessful() else 1)
