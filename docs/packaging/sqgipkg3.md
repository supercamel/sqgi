# sqgipkg3 manifest and CLI reference

`sqgipkg3` reads strict JSON from `sqgipkg.json`. A project needs
`schema_version`, `name`, `id` and `entry`. Unknown fields are errors.
Use the [JSON Schema](https://github.com/supercamel/sqgi/blob/master/tools/sqgipkg3.schema.json)
for editor completion and `sqgipkg3 check` for checks that depend on the
project and host. For a complete walkthrough, see [First package](README.md).

## Quick start

Run `init` once in a new project. Choose a template that matches your layout.
None of these commands creates application code, assets or native sources.

| Command | Entry to supply | Other generated settings |
| --- | --- | --- |
| `sqgipkg3 init` or `init minimal` | `main.nut` | No targets declared |
| `sqgipkg3 init gtk4` | `src/main.nut` | GTK 4 and a dark theme preference |
| `sqgipkg3 init multiplatform` | `src/main.nut` | GTK 4, `assets/` and Linux, Windows and Android targets |
| `sqgipkg3 init native` | Meson project in `native/` | Desktop executable named `app` and a Windows directory |

Edit `name`, `id` and the entry path. Remove the generated `assets` rule if
your app has no assets. Keep your manifest when you add another platform.
Use [migration](migration.md) for an existing v1 or v2 file.

## Schema v3 manifest

This example assumes a script in `src/` and a directory named `assets/` beside
`src/`. All paths in the manifest are relative to its directory unless absolute.

```json
{
  "schema_version": 3,
  "name": "Gallery",
  "id": "org.example.gallery",
  "version": "1.0.0",
  "entry": "src/main.nut",
  "features": ["gtk4", "svg"],
  "assets": ["assets"],
  "gtk": { "dark": true },
  "targets": {
    "linux": {
      "arches": ["x86_64", "aarch64"],
      "baseline": "ubuntu-24.04",
      "desktop": { "categories": ["Graphics"] }
    },
    "windows": { "format": "installer", "installer": { "side_by_side": true } },
    "android": { "arches": ["arm64-v8a", "x86_64"], "format": "apk" }
  }
}
```

| Field | How it is used |
| --- | --- |
| `schema_version` | The number `3`. |
| `name`, `id` | Display name and reverse-DNS application ID. Use letters, digits and underscores in Android ID components, starting each with a letter. |
| `version` | Defaults to `"0.1.0"`. Used for the Windows installer and Android version name. Set Android's numeric `version_code` separately. |
| `entry` | Squirrel path or [native executable description](desktop.md#native-entry-apps-and-native-modules). |
| `source_root` | Root for local script layout. Defaults to the directory containing the entry script. |
| `icon` | Linux and Android launcher artwork. See [platform icon settings](assets.md#application-and-widget-icons) for Windows ICO files. |
| `modules`, `assets` | Installed Squirrel libraries and app data, described below. |
| `features`, `gtk` | Dependency shorthands and desktop settings. |
| `runtime`, `native` | Optional [SQGI source recipe](desktop.md#runtime-selection) and native projects. |
| `targets` | Per-platform settings under `linux`, `windows` and `android`. |

## Scripts and assets

The packager follows literal local imports from the entry point. For a tree
with `src/main.nut` and `src/ui/view.nut`, use `import("ui/view.nut")` in
the entry. Set `source_root` to a shared parent when imports span multiple
directories. A computed path can escape static discovery. Check the packaged
app with its sources unavailable.

See [Images, translations, icons and themes](assets.md) for a complete
project, a directory layout and examples of reading files from Squirrel.

Use `assets` for data. A directory name keeps its relative layout. An object
lets you choose the destination directory, include or exclude globs and allow
a missing optional input. The following fragment places the files below
`art/` in `images/` under the app root, omitting drafts.

```json
{
  "assets": [
    { "from": "art", "to": "images", "include": ["**"], "exclude": ["drafts/**"] },
    { "from": "extras", "optional": true }
  ]
}
```

A required rule must match at least one file. For a single file,
`{"from": "data/logo.png", "to": "images"}` places it at `images/logo.png`.
The packager adds the platform-specific root, such as `usr/share/sqgi/app`
on Linux or `share/sqgi/app` on Windows. Keep those prefixes out of `to`.
Use `import("system").paths.app_share` to locate the packaged app root.
It can be null when running an unpackaged script. See [runtime paths](../api/README.md#importsystem)
for the difference between development and packaged runs.

## Installed Squirrel modules

Since 0.3.17 a bare `import("squeeze.nut")` can resolve an installed library.
If ordinary script lookup finds no file, SQGI looks for `squeeze/squeeze.nut`
under `import("system").paths.modules`. Use `import("./squeeze.nut")` to request
a local path explicitly.

Install each library on the build machine and list its name without `.nut`.

```json
{
  "schema_version": 3,
  "name": "Counter",
  "id": "org.example.counter",
  "entry": "main.nut",
  "modules": ["squeeze"]
}
```

Check the resolved `modules` with `sqgipkg3 explain --json`. A missing module
entry fails resolution. Names must start with a letter and contain only
letters, digits, underscores and hyphens. Names differing only in case are
duplicates.

The packager compiles the module's whole `.nut` tree so dynamically loaded
siblings are available. Keep test scripts and unrelated files outside that
tree. Module scripts must be regular files and cannot overlap staged app
files. Declare additional libraries separately. Use `assets` for data and
platform packages or native projects for shared libraries and GI metadata.

### Packaging workers

For a worker shipped with an installed module, declare the module once.
The packager includes its sibling scripts even when the application never
imports them. For workers in your own application, literal import discovery
cannot infer a script passed to Gio. Include the worker and its dependencies
explicitly, for example with an `assets` rule that preserves their directory.

Use [the runtime paths](../api/README.md#launch-a-sibling-script) to launch
the worker from any directory. These paths require **SQGI 0.3.23 or later
inside the bundle**. The build CLI and the packaged interpreter can have
different versions. If the prebuilt package is older, select a
[source runtime](desktop.md#runtime-selection) and install the updated module
in the build CLI's module directory. Rebuild and test from outside the project
with the host interpreter absent from `PATH`.

## Features

| Feature | Scope |
| --- | --- |
| `gtk4` | GTK 4. Adds desktop SVG loading and the Windows Adwaita icon theme. |
| `adwaita` | Implies GTK 4. Adds libadwaita on Linux and Windows, including desktop schemas on Windows. No automatic Android libadwaita package. |
| `svg` | GdkPixbuf and SVG support, including `media-librsvg` on Android. |
| `gee` | Libgee, including `extras-libgee` on Android. |
| `gtksourceview5` | GTK 4 and GtkSourceView 5, including `extras-gtksourceview5` on Android. |
| `gstreamer` | GStreamer media dependencies. Verify the plugins needed for each pipeline. |
| `gdk-pixbuf` | Image loading support. |
| `soup3` | libsoup 3 networking support. |

## CLI commands

Place the command before its flags. Omitting the command runs `build`.
Use `sqgipkg3 --help` for the installed CLI.

| Command | Purpose |
| --- | --- |
| `init [template]` | Create one manifest. Use `-m FILE` for a different filename. |
| `migrate [file]` | Print converted JSON. `--write` replaces the input file. |
| `explain --json` | Inspect the selected configuration or configurations. |
| `check --json` | Check the manifest, inputs and host requirements. Returns nonzero on errors. |
| `build` | Produce the selected packages. See [automation](automation.md) for locks, logs and output handling. |
| `packages -p PLATFORM` | Query the Ooblerg catalog as JSON. Use `-a` for the target architecture. |
| `preview -p android` | Run an Android Squirrel project with desktop GTK and isolated XDG directories. |
| `clean` | Remove project build and output directories, including conventional `build/` and `dist/` paths. Review their contents first. |
| `setup`, `emulator` | Prepare the Android host or manage the shared emulator. |
| `deploy`, `install`, `run`, `sync`, `watch`, `logs`, `reset` | [Android deployment and iteration](android.md#deploying-and-updating-an-app). |

### Platform selection

An explicit `-p` or `--platform` selects `linux`, `windows` or `android`.
Android device commands default to Android. For ordinary manifest commands,
a single declared target wins. With zero or multiple targets, the default
is Windows on Windows and Linux on other hosts. A list of platforms does
not trigger a build of all of them. Set `-p` explicitly in scripts.

Use `-a` or `--arch` to select one Linux architecture or Android ABI. Windows
builds use x86-64. Pass the same flags to `explain`, `check` and `build`.
`-m` or `--manifest` selects another manifest. `-o` or `--output` overrides
the output directory. See [Linux and Windows](desktop.md) and
[Android](android.md) for defaults and formats.
