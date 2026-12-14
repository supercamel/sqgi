# Build your first package with sqgipkg3

Use `sqgipkg3` for new projects. It reads `sqgipkg.json`, packages your
application and its runtime, and builds one platform at a time. This walkthrough
builds a small command-line program on Linux or Windows. For a graphical app
that also runs on Android, start with the [GTK example](examples/README.md#gtk-window).

Already have a manifest? Check `schema_version`. For version 3, keep your file
and skip to [Check the plan](#check-the-plan). For version 1, version 2 or a
file without a version, see [Migrate from sqgipkg](migration.md).

## Create the application

[Install SQGI](../index.md#build-from-source-on-linux) and run `sqgipkg3 --help`.
Create a directory called `hello` and save this as `hello/main.nut`.

```squirrel
print("Hello from SQGI!\n")
```

From inside `hello`, run the program and create a manifest.

```sh
sqgicheck main.nut
sqgi main.nut
sqgipkg3 init minimal
```

`init` writes only `sqgipkg.json` and refuses to overwrite an existing file.
Set its contents to the following, or download the
[example manifest](examples/hello/sqgipkg.json). The name determines the
output filename. The Windows console option lets you see the greeting.

```json
{
  "schema_version": 3,
  "name": "Hello",
  "id": "org.example.hello",
  "version": "0.1.0",
  "entry": "main.nut",
  "targets": {
    "linux": { "arches": ["x86_64", "aarch64"] },
    "windows": { "format": "dir", "console": true }
  }
}
```

## Check the plan

Pick one target. On an x86-64 Linux machine, run the following commands.
For Linux ARM64 use `-a aarch64`. On Windows use `-p windows` without `-a`.

```sh
sqgipkg3 explain -p linux -a x86_64 --json
sqgipkg3 check -p linux -a x86_64 --json
```

`explain` shows the selected configurations, including the entry path, runtime,
packages and output directory. `check` also checks local prerequisites. Read
`diagnostics` if the command fails. A successful check still leaves the build
and an actual launch to verify.

## Build and launch

On **Linux**, the first build downloads packages and AppImage tooling. Ubuntu
hosts need the libsoup 3 typelib, GLib networking and CA certificates for
downloads. Run these commands from the same directory.

```sh
sqgipkg3 build -p linux -a x86_64
APPIMAGE_EXTRACT_AND_RUN=1 ./dist-linux-x86_64/Hello.AppImage
```

The environment variable lets the AppImage run without FUSE. On **Windows**
use PowerShell and keep the entire output directory together.

```powershell
sqgipkg3 check -p windows
sqgipkg3 build -p windows
.\dist-windows-x86_64\Hello\Hello.exe
```

Both programs should print `Hello from SQGI!`. Distribution builds compile
Squirrel scripts to bytecode, including Android debug builds. A packaged file
with a `.nut` name can contain bytecode.

## Where to go next

- [Example apps](examples/README.md) includes complete source files and matching manifests.
- [Images, translations, icons and themes](assets.md) shows how to ship app data,
  look up localized strings and load CSS in a working GTK application.
- [Manifest and CLI reference](sqgipkg3.md) covers imports, installed modules, assets and commands.
- [Linux and Windows](desktop.md) covers dependencies, native code and installer options.
- [Android](android.md) covers setup, deployment, signing and bundles.
- [Build automation and locks](automation.md) shows how to select and verify artifacts in CI.
- The [sqgipkg skill](https://github.com/supercamel/sqgi/tree/master/skills/sqgipkg)
  provides the same workflow for coding agents.

To run the CLI from a source checkout without installing its wrapper, use
`build/sqgi tools/sqgipkg3 explain -m /path/to/app/sqgipkg.json --json`
from the repository root. This uses the checkout's packager. The runtime
included in the finished app is [selected separately](desktop.md#runtime-selection).
