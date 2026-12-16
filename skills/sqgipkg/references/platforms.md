# sqgipkg3 platform recipe

Keep only the platforms the application needs. This example assumes an
existing `src/main.nut` using GTK 4. Replace the example identity and
keep it consistent with the application code.

```json
{
  "schema_version": 3,
  "name": "Window",
  "id": "org.example.window",
  "version": "0.1.0",
  "entry": "src/main.nut",
  "features": ["gtk4"],
  "targets": {
    "linux": { "arches": ["x86_64", "aarch64"] },
    "windows": { "format": "installer" },
    "android": {
      "arches": ["arm64-v8a", "x86_64"],
      "format": "apk",
      "min_sdk": 31,
      "version_code": 1
    }
  }
}
```

## Selectors

Pass the same selector to `sqgipkg3 explain`, `check` and `build`.
Use `-m FILE` to select a different manifest. With a single declared
target that platform is the default. Otherwise the default is Windows on
Windows and Linux on other hosts. Select each requested platform explicitly.

| Output | Selector | Notes |
| --- | --- | --- |
| Linux AppImages | `-p linux` | All declared Linux arches. Add `-a x86_64` or `-a aarch64` for one. |
| Windows x86-64 | `-p windows` | `targets.windows.format` is `installer` (default) or `dir`. Use `console: true` for terminal apps. |
| Android APK | `-p android -a arm64-v8a` | Use `-a x86_64` for that ABI. Omit `-a` for an APK per declared ABI. |
| Android App Bundle | `-p android` | Set `targets.android.format` to `aab`. Omit `-a` to include all declared ABIs in one bundle. |

## Dependencies and runtime

- Omit `runtime` for the prebuilt Squirrel runtime. To compile SQGI itself,
  choose `runtime.source` for a local checkout or `runtime.sqgi` for a real
  Git tag or commit. Verify the ref. A version printed by `sqgi --version`
  need not have a matching tag. `runtime.jit` controls the bytecode JIT.
- `features` accepts `gtk4`, `adwaita`, `svg`, `gee`, `gtksourceview5`,
  `gstreamer`, `gdk-pixbuf` and `soup3`. GTK 4 includes desktop SVG
  support. Add `svg` for Android SVG loading. Keep GTK's default fonts
  unless the project specifies otherwise.
- Use literal script imports where possible. With SQGI 0.3.17 or later,
  declare installed Squirrel libraries under `modules` by name without
  `.nut`. The build host must supply each `NAME/NAME.nut` under the SQGI
  module root. The packager compiles sibling scripts too.
- AppImages require a Linux host. `targets.linux.baseline` selects Ubuntu
  24.04 (default) or 22.04. Put Ooblerg packages in `packages`, Ubuntu
  runtime packages in `deb_packages` and development packages in
  `build_packages` under `targets.linux`. Source builds may need a target
  compiler. Standard recipes prepare their own sysroot and cross files.
- Windows installer builds need NSIS and Python 3. Inspect
  `targets.windows.installer` for customizations. A directory build must
  retain its DLLs, data, typelibs and launcher together.
- `native[].platforms` filters recipes. `host_tools` lists tools such as
  `valac`. `install_to_staging` merges installed schemas, icons and locales
  and defaults to true for Meson/CMake entry projects. Use
  `native[].packages.android` for a prebuilt project library and
  `targets.android.namespaces` for additional GI namespaces.

## Application assets

Read the [worked example](https://sqgi.readthedocs.io/en/latest/packaging/assets/)
when shipping images, translations, icons or themes. Use `assets` for files the
app reads under `import("system").paths.app_share`. A directory shorthand
keeps its layout. For one file set `to` to the destination directory, as in
`{"from":"art/logo.png","to":"images"}`. Filter directory contents with
`include` and `exclude`. Reserve `optional` for files the app can do without.

Use top-level `icon` for Linux and Android, and
`targets.windows.installer.icon` for Windows ICO artwork. For an in-app
picture, include the file as an asset too. Compile gettext catalogs before
packaging and bind the app's domain to the shipped locale directory.
GTK theme names select available themes. Load app-specific CSS explicitly.
Check the staged paths and launch outside the source tree.

## Android setup and signing

Run `sqgipkg3 setup --check --json` first. For a missing SDK, use a
compatible JDK such as JDK 21 and `sqgipkg3 setup --accept-licenses` when
acceptance of the Android SDK terms is authorized. Setup saves tool paths.
Prebuilt script apps require neither the NDK nor an emulator to build.
Use `--native` for native tool setup and `--emulator` only when needed.
The default Ooblerg SDK is `noble-android-r11`. Android defaults to the
interpreter. For handwritten ARM64 or x86-64 kernels and the experimental
bytecode JIT, use a source runtime and set `targets.android.compiler` to
`native` (`platforms.android.compiler` for v2). Set `runtime.jit` to `false`
for kernels only. The deprecated `llvm` option adds a separate compiler package.

Debug builds reuse a debug keystore. If workspace-local signing state is
needed, set `ANDROID_USER_HOME` to a persistent ignored directory and unset
`ANDROID_PREFS_ROOT` and `ANDROID_SDK_HOME`. For a release, pass `--release`
and supply the existing signing identity through `SQGI_ANDROID_KEYSTORE`,
`SQGI_ANDROID_KEY_ALIAS`, `SQGI_ANDROID_STORE_PASSWORD` and
`SQGI_ANDROID_KEY_PASSWORD`. Keep credentials out of manifests and logs.

For requested deployment, choose the serial from `adb devices` and use
`sqgipkg3 deploy --serial SERIAL`. Use `install --artifact PATH` for an
existing APK or AAB. `watch` and `sync` update a deployed debug build.
For host preview use `sqgipkg3 preview -p android`.

## Migration

For a requested upgrade, back up the original. `sqgipkg3 migrate` prints
a preview. Save it to a separate file beside the original and use
`sqgipkg3 check -m sqgipkg.v3.json -p PLATFORM --json`. Review identity,
entry, version, assets, native recipes, runtime selection, platform settings
and build scripts. Recheck each target. `sqgipkg3 migrate --write` replaces
the original. If you edited the preview, install the reviewed file instead.
Regenerate any requested locks from the final manifest.

See the [v3 reference](https://sqgi.readthedocs.io/en/latest/packaging/sqgipkg3/),
[Android guide](https://sqgi.readthedocs.io/en/latest/packaging/android/),
[migration checklist](https://sqgi.readthedocs.io/en/latest/packaging/migration/)
and [v1/v2 guide](https://sqgi.readthedocs.io/en/latest/packaging/10-simple-manifests/).
