# Migrate from sqgipkg to sqgipkg3

Both CLIs use the filename `sqgipkg.json`. The value of `schema_version`
determines which CLI to use. Keep `sqgipkg` for existing v1 or v2 projects
until you have checked the conversion. Use `sqgipkg3` for version 3.

## Preview the conversion

Start with a backed-up or committed manifest. In the project directory,
inspect the output without changing the original.

```sh
sqgipkg3 migrate
```

For an existing file with a different name, use `sqgipkg3 migrate old.json`.
To test the conversion on Linux, save the preview **beside the original**
so that relative paths still work. Choose a fresh filename for the preview.
These commands use a POSIX shell.

```sh
sqgipkg3 migrate > sqgipkg.v3.json
sqgipkg3 explain -m sqgipkg.v3.json -p linux --json
sqgipkg3 check -m sqgipkg.v3.json -p linux -a x86_64 --json
sqgipkg3 build -m sqgipkg.v3.json -p linux -a x86_64
```

Never redirect the command into its own input file. The shell would truncate
the manifest before the CLI reads it. If conversion fails, inspect the
diagnostic before using the preview as JSON.

## Review the changes

Migration translates recognized fields. Review the whole diff even if
`check` passes. For example, a v2 Windows `"format": "directory"` becomes
`"format": "dir"`, and a v2 platform list needs separate CLI invocations.

| Older project | Schema v3 equivalent or action |
| --- | --- |
| `app_id` | `id`. Verify the existing application identity, especially for installed Android apps. |
| `script` or a Squirrel `entry.path` | `entry` as a path string. Move the script root to `source_root`. |
| `files` and `resources` | Review `assets` paths and globs. Destinations are relative to the packaged app root. Check single files and renamed outputs. |
| `script_dirs` or dynamically computed imports | Review what the packager discovers. Use literal imports or [installed modules](sqgipkg3.md#installed-squirrel-modules) where appropriate. |
| `platforms.linux.architectures` | `targets.linux.arches` with `x86_64` or `aarch64`. |
| `platforms.windows.format` and `windows.nsis_options` | `targets.windows.format` and `targets.windows.installer`. Check the installer version and shortcuts. |
| `platforms.android.architectures` and `variant` | `targets.android.arches` and the `--release` flag. Debug is the default. |
| Platform-specific version strings | One top-level `version`. Check for a generated `0.1.0` and preserve the Android `version_code`. |
| `native_projects` and per-platform packages | `native` with `packages.linux`, `packages.windows` or `packages.android`. Recheck build commands, platform filters, GI settings and data installation. |
| Runtime choice or source checkout | Omit `runtime` for the prebuilt runtime or specify a [source recipe](desktop.md#runtime-selection). |
| `--target all` | Run `build -p linux`, `build -p windows` and `build -p android` separately for the platforms you distribute. |
| `--build-result FILE` | Read [per-output build reports](automation.md#collect-the-artifacts) after the command succeeds. |

## Switch over

Test a build for each supported platform. Launch it outside the project
directory and check imports, resources, native code and any installer or
device updates.

If you kept the preview unchanged, `sqgipkg3 migrate --write` converts
the **original** file in place. If you edited the preview, put the reviewed
file at `sqgipkg.json` instead. Re-running migration would discard those
edits. Update scripts and CI to call `sqgipkg3`, then regenerate any
[dependency lock](automation.md#lock-dependency-inputs) from the final
manifest. Keep the previous manifest and lock together for rollback.

For an older workflow that still needs the original CLI, see
[legacy simple manifests](10-simple-manifests.md) and
[legacy Android packaging](legacy-android.md).
