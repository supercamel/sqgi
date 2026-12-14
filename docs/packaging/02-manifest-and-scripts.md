# Legacy sqgipkg · 2. Use A Manifest And Package More Scripts

!!! note "Existing sqgipkg projects (schema v1 or v2)"
    These examples use the legacy CLI. For schema v3, see
    [Schema v3 reference](sqgipkg3.md) or the [migration guide](migration.md).

A manifest gives the package a stable name and tells `sqgipkg` what extra script
paths to include.

## Add sqgipkg.json

Project:

```text
hello-sqgi/
  main.nut
  sqgipkg.json
```

`sqgipkg.json`:

```json
{
  "name": "HelloSqgi",
  "script": "main.nut",
  "script_dirs": [
    "."
  ]
}
```

Build and check it:

```sh
sqgipkg --doctor
sqgipkg --smoke-test ""
```

The output is now named from the manifest:

```text
dist-linux-x86_64/HelloSqgi.AppImage
```

If `script` is omitted and `main.nut` exists beside the manifest, `sqgipkg` uses
`main.nut` automatically.

## Desktop Identity

GUI apps should use the same desktop application id as their `Gio.Application`
or `Gtk.Application` id. This lets Linux shells match the running window to the
AppImage desktop file and icon:

```json
{
  "name": "HelloSqgi",
  "app_id": "org.example.HelloSqgi",
  "icon": "assets/hello.png",
  "desktop_terminal": false,
  "desktop_categories": [
    "Utility"
  ]
}
```

If `app_id` is omitted, `sqgipkg` keeps the older behavior and derives a
sanitized id from `name`. If `icon` is omitted, `sqgipkg` writes its default
placeholder icon.

## Local Imports Are Followed

Suppose the app grows:

```text
hello-sqgi/
  main.nut
  ui/window.nut
  lib/config.nut
  sqgipkg.json
```

If `main.nut` imports local files with literal paths, `sqgipkg` follows them:

```squirrel
local Window = import("ui/window.nut")
local Config = import("lib/config.nut")
```

That is enough for normal static imports. Keep `script_dirs` when your app loads
scripts dynamically, when scripts are selected by config, or when you want to
stage a whole source tree.

## Add Individual Scripts

Use `scripts` for exact script files:

```json
{
  "name": "HelloSqgi",
  "script": "main.nut",
  "scripts": [
    "src/config.nut",
    "src/ui/window.nut=ui/window.nut",
    {
      "path": "plugins/about.nut",
      "dest": "plugins/about.nut"
    }
  ]
}
```

The destination is relative to the packaged SQGI app script directory.

## Bytecode And Compatibility Paths

Scripts are always compiled to `.cnut` bytecode:

```text
usr/share/sqgi/app/main.cnut
usr/share/sqgi/app/main.nut -> main.cnut
usr/share/sqgi/app/ui/window.cnut
usr/share/sqgi/app/ui/window.nut -> window.cnut
```

Windows and Android packages copy bytecode compatibility files instead of symlinking them.

All distribution targets require bytecode. Remove `compile_scripts: false` or
`--no-compile-scripts` from older projects; these settings now produce an error.
Scripts copied through file rules, resources, native installs, or dependencies
are compiled before packaging too. A `.nut` filename in a package is a bytecode
compatibility path, not Squirrel source.

## Start From A Template

Create a starter manifest:

```sh
sqgipkg --init simple
```

Other templates are available:

```sh
sqgipkg --init gtk4
sqgipkg --init gtk4-gstreamer
sqgipkg --init native-gobject
sqgipkg --init native-vala
```

Next: [add resources and exact files](03-resources-and-files.md).
