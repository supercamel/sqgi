---
name: sqgipkg
description: Package SQGI/Squirrel and native GTK applications with sqgipkg3 (schema v3) or legacy sqgipkg (schema v2) to create unattended AppImage, Windows installer, or Android APK builds. Use the installed CLI, manifests, and build reports for ordinary application packaging; packager implementation changes are a separate task.
---

# Package with sqgipkg / sqgipkg3

Deliver the requested packages and a repeatable command or small script. Start
with the installed tool's public interface. Prefer `sqgipkg3` (schema v3) for
new manifests when installed; keep legacy `sqgipkg` for existing v2 manifests
unless the user asks to migrate (`sqgipkg3 migrate --write`). Ordinary packaging
should not require reading `sqgipkg_lib`, the full schema, or the packager's
build implementation.

## Configure

1. Read the application's existing manifest and entry script. Preserve existing
   choices (`schema_version: 3` with `sqgipkg3`, or `schema_version: 2` with
   `sqgipkg`) unless the user requests an upgrade.
2. For a new GTK4 manifest, run `sqgipkg3 init gtk4` (or `sqgipkg init gtk4`
   on legacy installs) in the application directory. This creates **only the
   manifest**, not the application. Set `name`, `id` (v3) / `app_id` (v2), and
   the entry path in JSON; `main.nut` is the default script. Keep an existing
   manifest instead of reinitializing it.
3. Declare only the features and targets the user requested (v3 supports
   `features`: `gtk4`, `adwaita`, `svg`, `gee`, `gtksourceview5`, `gstreamer`,
   `gdk-pixbuf`, `soup3`). `gtk4` automatically includes SVG pixbuf support on
   Linux and Windows (plus `adwaita-icon-theme` on Windows); `adwaita` adds
   `gsettings-desktop-schemas` on Windows; add `svg` when SVG rendering is also
   needed on Android (`media-librsvg`). Let the packager select GTK
   dependencies, typelibs, launchers, and package layouts. Keep GTK's default
   fonts unless the application requires otherwise.

When authoring or changing Squirrel code, run `sqgicheck main.nut` (or the actual
entry path) before packaging, when installed. SQGI enum members use names such
as `Gtk.Orientation.vertical`. `sqgipkg check` checks packaging configuration;
it does not replace static checking or runtime tests of the application.

For multiple architectures, Windows, or Android, read
[the platform recipe](references/platforms.md). It covers the manifest matrix,
runtime choice, prerequisites, and signing. A single Linux build can start with
the generated manifest and the application's `main.nut`.

## Check, then build

```sh
sqgipkg3 check --json          # or: sqgipkg check --json
```

Fix reported diagnostics. If the selected configuration is unclear, use
`sqgipkg3 explain --json` (or `sqgipkg explain --json`) and inspect just the
relevant target. These commands do not fetch or build; passing check is not a
runtime test. In `sqgipkg3`, select a platform and architecture with
`-p <linux|windows|android>` and `-a <arch>` (legacy `sqgipkg` uses
`--target` and `--arch`).

A minimal unattended entry point, saved as executable `build-all` beside the
manifest, is:

```sh
#!/bin/sh
set -eu
cd -- "$(dirname -- "$0")"
mkdir -p logs
run_dir=$(mktemp -d "$PWD/logs/build.XXXXXX")
exec sqgipkg build --build-result "$run_dir/result.json" "$@"
```

For dependency locking, run `./build-all --write-lock` once, retain
`sqgipkg.lock.json`, then use `./build-all --locked` for subsequent builds.
Regenerate the lock deliberately after changing the manifest or dependencies.
Locking is optional unless the task requires pinned dependency inputs; it does
not pin the host toolchain or guarantee identical output bytes.

## Wait and assess

Leave the build running. Prefer completion notifications or the execution
environment's supported wait mechanism. When polling is necessary, follow
`poll_after_seconds` in the result report or the CLI's suggested interval
(currently 120 seconds). Silence alone is not a failure. Avoid rereading full
logs on every poll; detailed dependency logs are retained and their path is
printed. Use `--verbose` only when diagnosing those details.

Check the process exit code and final report. The report supplies `status` and
`artifacts` with paths, architectures, and package kinds. Reuse it for automation.
Add custom extraction, provenance collection, or runtime tests when required by
the user's acceptance criteria or a concrete failure. Report package creation
and runtime validation separately.

## Resolve a failure without a source tour

Read the error and a bounded tail of its log. Use `sqgipkg3 --help` (or
`sqgipkg --help` / `sqgipkg --help-all`) for option discovery. For Android host
problems, use `sqgipkg3 setup --check --json` (or `sqgipkg setup --platform android --check --json`).
Consult the relevant packaging documentation section (`docs/packaging/sqgipkg3.md`
or `docs/packaging/android.md`) if these leave a specific question unanswered.

Change the manifest or environment indicated by the diagnostic, then retry the
affected target. Inspect packager source only when evidence points to a tool bug
or the user asks to change sqgipkg. Preserve a small reproducer for that case.
