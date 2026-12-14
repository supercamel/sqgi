# Launching a sibling SQGI worker from a packaged module

**Goal.** Let a Squirrel library start a sibling script with the same SQGI runtime that loaded it. The application should be able to launch from any directory, keep that directory for relative user files, and have no knowledge of the package layout.

The concrete case is [sqsql at bc3798a](https://github.com/supercamel/sqsql/tree/bc3798a9dc673ad84cb0789f2ad6deda4154971f), alongside this checkout in `../sqsql`. Its `examples/squeeze/main.nut` changes the whole process's working directory and sets `SQSQL_SQGI` on Linux. Remove that block in a **test copy** to expose the failure. The packaged server starts successfully. The first `GET /books/dune` opens async SQLite and returns HTTP 500. With an interpreter on `PATH`, the child reports the following error.

~~~text
sqgi: failed to load script: sqsql/sqsql/sqlite-worker.nut
~~~

## Two independent paths

1. **Worker file.** [sqgipkg3](tools/sqgipkg3_lib/resolve.nut) compiles all installed module scripts with stable relative names in `stage_app_scripts`. [The compiler helper](tools/sqgipkg_lib/staging.nut) passes that name to `compilestring`. The file is present. Both `__FILE__` and `getstackinfos(1).src` report the logical name in bytecode. [sqsql/sqlite-async.nut](https://github.com/supercamel/sqsql/blob/bc3798a9dc673ad84cb0789f2ad6deda4154971f/sqsql/sqlite-async.nut) derives a sibling filename from that name and passes it to `Gio.Subprocess.new`. [The CLI](src/main.c) loads the filename with `sqstd_loadfile` relative to the inherited working directory. It never calls the import resolver.
2. **Interpreter.** `GLib.find_program_in_path("sqgi")` can find a different runtime or none. This machine's normal shell selects `/usr/local/bin/sqgi`. [AppRun](tools/sqgipkg_lib/appimage.nut) executes `$SQGI_APPDIR/usr/bin/sqgi` inside the image without adding its bin directory to `PATH`. That path is relative to the image root, independent of the host install prefix. The [Windows launcher](tools/sqgipkg_lib/windows/launcher.cpp) sets `SQGI` and puts its bundled `bin` on `PATH`. The worker still needs the correct script path on Windows.

[The import code](src/sqgi_import.c) already tracks the file it loaded. See `sqgi_resolve_nut_import_path`, `sqgi_import_current_file`, and `sqgi_import_nut`. It pushes a file frame around module evaluation and pops it afterwards. A later async handler cannot assume that the active import frame still identifies its defining module. [The system module](src/sqgi_system.c) exposes `paths.modules` and `paths.app_share`, but neither identifies a particular loaded file or the running interpreter.

## Minimal reproduction

Run in Bash with `sqgi` on `PATH`. This uses the same bytecode naming technique as the packager. It needs no installed Squirrel modules, database or package build.

~~~sh
(
  set -eu
  sq="$(command -v sqgi)"
  "$sq" --version
  tmp="$(mktemp -d)"
  cd "$tmp"
  mkdir -p "app share/lib" elsewhere
  cat > parent.nut <<'NUT'
local GLib = import("GLib")
local src = getstackinfos(1).src
local child = GLib.path_get_dirname(src) + "/worker.nut"
print(__FILE__ + " | " + src + "\n")
print("from cwd: " + GLib.file_test(child, GLib.FileTest.is_regular) + "\n")
import("./worker.nut")
NUT
  echo 'print("worker ran\n")' > "app share/lib/worker.nut"
  "$sq" -e 'local src = import("GLib").file_get_contents("parent.nut")
    writeclosuretofile("app share/lib/parent.nut", compilestring(src, "lib/parent.nut"))'
  export SQGI_APP_SHARE="$tmp/app share"
  cd elsewhere
  "$sq" -e 'import("lib/parent.nut")'
  "$sq" lib/worker.nut || echo "relative CLI path failed"
  "$sq" "$SQGI_APP_SHARE/lib/worker.nut"
)
~~~

The two source names are both `lib/parent.nut`. The file check prints `false`. The import runs the worker, the relative CLI invocation fails, and the absolute CLI invocation runs the worker. This isolates the missing runtime path. An explicit relative CLI filename resolving from the caller's working directory is reasonable behavior.

I reproduced this on Linux with `/usr/local/bin/sqgi` 0.3.2, `build/sqgi` 0.3.16 and Ooblerg SQGI 0.3.19. The inspected source checkout was `e28ee5c`. Rebuild the checkout before evaluating changes. The installed-module example requires SQGI 0.3.17 or newer.

## Suggested direction

Expose the two paths in SQGI first. API names below are illustrative and do not exist yet.

~~~squirrel
// Capture the sibling path while the module is loading.
local worker = sqgi.resolveSibling("sqlite-worker.nut")
local runtime = import("system").paths.executable

// Later, when a connection opens, use the existing Gio pipes.
local flags = Gio.SubprocessFlags.stdin_pipe | Gio.SubprocessFlags.stdout_pipe
local child = Gio.Subprocess.new([runtime, worker], flags)
~~~

- Resolve a sibling against the actual loaded module directory, even if the working directory has another file of the same name. Return an absolute native path without executing the sibling. A module directory exposed at load time would also work. Document how to capture it for later callbacks.
- Expose the running SQGI interpreter's absolute path on Linux and Windows. Define what happens in embedded hosts that cannot run a script as a child. Preserve the application's explicit `SQSQL_SQGI` override in sqsql.
- Keep relative debug names for relocatable bytecode. Avoid changing global import precedence, process-wide environment or working directory to solve worker lookup.
- Gio already handles spawning, pipes and async waits. A small SQGI helper for launching another Squirrel script could wrap these primitives if useful. A full subprocess module is optional. Check [Squeeze's application worker](../squeeze/src/applications.nut) and [runner lookup](../squeeze/src/workers.nut) for a second consumer.

## End-to-end verification

1. Add runtime tests for source and relocated bytecode with a nested module, a directory containing spaces, and a same-named file in the launch directory. Resolve during module load and spawn later, after the import returns. Verify the child's interpreter and script and the parent's unchanged working directory. Keep relative database paths relative to the caller.
2. Test ordinary installs including `/usr/local`, the Linux x86-64 AppImage with no host SQGI or a different SQGI on `PATH`, and a Windows x64 directory under Wine or native Windows. Check any explicit interpreter override separately.
3. For the real app, install `sqsql` and `squeeze` under the build runtime's module root. Stage the updated sqsql scripts there. The packager reads installed module scripts, so editing the sibling checkout alone will not update the build. Make sure the packaged runtime also includes the SQGI changes. The default prebuilt Ooblerg runtime can differ from the local CLI.
4. In a copy of `../sqsql/examples/squeeze/` remove the `SQGI_APPDIR` workaround from `main.nut`. Use the manifest there with `sqgipkg3 check` and `sqgipkg3 build` for `-p linux -a x86_64` and `-p windows -a x86_64`. Run `BookServer.AppImage` or `BookServer/BookServer.exe` from outside the project. Request the printed URL and replace `dune` with `missing`. Expect **200** with `{"title":"Dune"}` and **404** respectively, including concurrent requests.
5. Once the runtime API is available, update sqsql's worker startup, example and `docs/guides/squeeze.md` together. Document the minimum runtime or fallback for older installations.

A temporary sqsql-only experiment resolved the worker under the app share and selected the bundled interpreter. Both packages passed the HTTP checks from an unrelated directory on Linux and Windows under Wine. That experiment was reverted. The application workaround remains in the published example.
