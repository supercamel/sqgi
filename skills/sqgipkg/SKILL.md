---
name: sqgipkg
description: Build, check, migrate or troubleshoot SQGI application packages with sqgipkg3 (schema v3) or maintain an existing sqgipkg v1/v2 project. Covers Squirrel and native GTK apps, Linux AppImages, Windows directories and NSIS installers, Android APKs and App Bundles, dependency locks and unattended builds.
---

# Package SQGI applications

Deliver the requested artifacts and repeatable commands. Use the installed
CLI and the project's manifest. Read the [platform recipe](references/platforms.md)
when selecting a runtime, targeting another architecture or platform, adding
native dependencies, signing, or migrating a project.

## Select the CLI

1. Read `sqgipkg.json` and identify the real entry point and build scripts.
   For `schema_version: 3` run `sqgipkg3`. For existing v1/v2 manifests or
   unversioned legacy projects keep `sqgipkg` unless migration was requested.
   Preserve the app ID, platform choices, version and signing identity.
2. For new projects prefer `sqgipkg3`. Check `sqgipkg3 --help`. If running
   from an uninstalled checkout, use `build/sqgi tools/sqgipkg3` from the
   repository root and `-m /path/to/app/sqgipkg.json`. A v3 manifest needs
   a v3 CLI.
3. Only initialize when there is no manifest. `sqgipkg3 init minimal` expects
   `main.nut`. `init gtk4` expects `src/main.nut`. `init multiplatform` also
   declares `assets/` and three platforms. `init native` expects a Meson
   project under `native/`. These commands create only the manifest.
   Set `name`, reverse-DNS `id`, `entry` and any required targets. Remove
   unused example settings and point the manifest at the existing sources.

## Check the selected target

For Squirrel code, run `sqgicheck` on the actual entry path when available.
For native entries check the build project instead. Confirm the package
configuration with the same platform, architecture, variant and manifest
flags you will use for the build. For example, for a Linux x86-64 script app
with `main.nut`, run the following from its project root.

```sh
sqgicheck main.nut
sqgipkg3 explain -p linux -a x86_64 --json
sqgipkg3 check -p linux -a x86_64 --json
```

Inspect `configurations` for the target, architecture, runtime and output.
Check the exit code, `ok` and `diagnostics`. A plan can resolve even when
the host lacks a build dependency. Correct the specific project or host
problem and retry that target.

## Build and verify

Run one platform per invocation. This POSIX example forwards the same
arguments to both stages. Save it beside the manifest as `build.sh` and
invoke it with `sh build.sh -p linux -a x86_64` or the requested selector.

```sh
#!/bin/sh
set -eu
cd "$(dirname "$0")"
sqgipkg3 check "$@" --json
exec sqgipkg3 build "$@"
```

For requested dependency locking, run a build with `--write-lock` for each
target in sequence, retain `sqgipkg.lock.json` beside the manifest, and
use `--locked` on later builds. Review changes before regenerating locks.
Keep separate build destinations when running jobs concurrently.

Leave builds running through quiet periods. Prefer a completion notification
or a blocking wait. If polling is necessary, follow the interval printed by
the CLI. Use a bounded tail of the relevant log on failure and `-v` for
additional detail when needed.

After a successful exit, inspect `sqgipkg-build.json` in **each** selected
output directory. Read `artifact` and verify the path exists. Check
`artifact_sha256` when supplied. A portable Windows artifact is a directory.
Reject stale output from failed runs. Run an appropriate launch or device
test when possible and report which artifacts were actually exercised.
Keep publishing and device installation within the user's requested scope.

## Existing sqgipkg projects

For v1/v2 use `sqgipkg check --json`, `sqgipkg explain --json` and
`sqgipkg build` with the project's existing selectors. Legacy
`--target all` and `--build-result FILE` belong to `sqgipkg`. Only the
legacy result file uses `status` and `artifacts`. See the
[migration checklist](references/platforms.md#migration) before upgrading.

For uncommon diagnostics consult the [packaging manual](https://sqgi.readthedocs.io/en/latest/packaging/)
and the help for the installed version. Inspect implementation code if the
task involves the packager itself or evidence suggests a tool bug.
