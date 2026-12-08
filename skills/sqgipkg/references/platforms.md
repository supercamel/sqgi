# Platform recipe

Use only the platforms and architectures requested. Below is the recommended
**Schema v3 (`sqgipkg3`)** multiplatform manifest (default Android SDK:
`noble-android-r10`), followed by notes on legacy v2 (`sqgipkg`). Replace the
application identity before checking.

## Schema v3 (`sqgipkg3`)

```json
{
  "schema_version": 3,
  "name": "My App",
  "id": "org.example.myapp",
  "version": "0.1.0",
  "entry": "main.nut",
  "features": ["gtk4"],
  "targets": {
    "linux": {
      "arches": ["x86_64", "aarch64"],
      "baseline": "ubuntu-24.04"
    },
    "windows": {
      "format": "installer"
    },
    "android": {
      "arches": ["arm64-v8a", "x86_64"],
      "format": "apk",
      "min_sdk": 31,
      "version_code": 1
    }
  }
}
```

Build each target with `sqgipkg3 build -p linux`, `sqgipkg3 build -p windows`,
and `sqgipkg3 build -p android` (add `--release` for Android release builds, or
`-a <arch>` for a single architecture).

Key v3 fields for complex apps:

- `features`: `gtk4`, `adwaita`, `svg`, `gee`, `gtksourceview5`, `gstreamer`,
  `gdk-pixbuf`, `soup3`. `gtk4` automatically includes SVG pixbuf support on
  Linux and Windows (plus `adwaita-icon-theme` on Windows); `adwaita` adds
  `gsettings-desktop-schemas` on Windows; add `svg` to also bundle
  `media-librsvg` on Android.
- `native[].platforms`: restrict a native entry (e.g. `["android"]` for an
  Android-only GI package).
- `native[].host_tools`: host build tools checked during `sqgipkg3 check` and
  before building (e.g. `["valac", "blueprint-compiler"]`).
- `native[].install_to_staging`: runs `meson install --destdir` / `cmake --install`
  and merges schemas, icons, and locales into staging (default `true` for
  Meson/CMake native entry apps).
- `targets.linux.build_packages`: `-dev` packages installed in the build
  sysroot only, never staged into the AppImage.
- `targets.android.namespaces`: extra GI namespaces (e.g. `["GstApp-1.0"]`)
  included alongside statically imported namespaces.
- Default Android SDK is `noble-android-r10`; override via `targets.android.sdk`
  only when pinning an older release.

## Legacy Schema v2 (`sqgipkg`)

This v2 example describes two Linux AppImages, one Windows x86_64 EXE
installer, and two Android APKs. Use `sqgipkg3 migrate --write` to convert v2
manifests to v3.

```json
{
  "schema_version": 2,
  "name": "My App",
  "app_id": "org.example.myapp",
  "target": "all",
  "features": ["gtk4"],
  "platforms": {
    "linux": {
      "runtime": "package",
      "architectures": ["x86_64", "aarch64"],
      "baseline": "ubuntu-24.04"
    },
    "windows": {
      "architectures": ["x86_64"],
      "format": "installer"
    },
    "android": {
      "architectures": ["arm64-v8a", "x86_64"],
      "format": "apk",
      "variant": "debug",
      "runtime": "package",
      "min_sdk": 31,
      "version_code": 1,
      "version_name": "0.1.0"
    }
  },
  "windows": { "runtime": "package" }
}
```

`target: "all"` expands this matrix, including for `check` and `explain`.
Linux calls ARM64 `aarch64`; Android calls it
`arm64-v8a`. Useful individual targets are `appimage`, `win-nsis`, and
`android-apk`; select an architecture with `--arch`.

## Runtime and host tools

Linux `runtime: "package"` uses published Ooblerg SQGI runtimes for both
architectures, avoiding a runtime source build and its compiler/development
dependencies. On an older installed packager that rejects this field, use the
source recipe below. For one native Linux architecture with an installed runtime,
omit this platform runtime selection.

When a particular source revision is required, use Linux `runtime: "inherit"`
and a top-level `runtime: {"sqgi": "TAG_OR_COMMIT", "jit": true}`. The recipe
builds that revision and generates the cross files. Use the revision requested
by the user or recorded by the project. A version
string from `sqgi --version` is not necessarily a published Git tag. An existing
checkout can instead be selected with `runtime.source`.

The prebuilt packages have their own published revisions; they do not inherit
a top-level source revision. Keep `jit: true` with prebuilt Linux and Windows
runtimes; these modes reject `jit: false`. If identical runtime revisions
or other runtime options are required, choose an appropriate source recipe.

Linux AppImages require a Linux host. Source recipes require their build tools
and the target compiler; an x86_64 Ubuntu host building aarch64 typically needs
`gcc-aarch64-linux-gnu` and `g++-aarch64-linux-gnu` alongside CMake/Ninja and normal
C/C++ build tools. Windows installers require `makensis` (NSIS) and Python 3.
Use `sqgipkg check` diagnostics to identify missing requirements. sqgipkg prepares
private dependency sysroots; do not manually unpack GTK dependencies or create
cross files for standard recipes. A Linux dependency baseline alone does not
guarantee compatibility with that distribution.

## Android setup and signing

Check the existing toolchain first:

```sh
sqgipkg setup --platform android --check --json
```

For missing SDK tools, `sqgipkg setup --platform android --accept-licenses`
prepares them using a compatible installed JDK. That flag accepts Google's SDK
terms; use it when acceptance is authorized. Setup saves paths for later builds.
If an existing SDK/JDK needs selecting, pass `--android-sdk-root PATH` and
`--java-home PATH` to setup. A prebuilt script app needs neither the NDK nor an
emulator merely to produce an APK. Provision an emulator only for requested
runtime testing or deployment.

Debug APKs create and reuse the Android debug keystore automatically. If the
task requires workspace-local signing state, put
`export ANDROID_USER_HOME="$PWD/.android"` in the build script, unset
`ANDROID_PREFS_ROOT` and `ANDROID_SDK_HOME`, and ignore `.android/` in version
control. The updated packager honors that directory; `setup --check` reports it.
Keep the directory across builds. Do not create custom key-generation scripts
or signing credentials just for debug builds. The deprecated preferences
variables name the parent directory, so setting them to the same path as
`ANDROID_USER_HOME` causes Gradle conflicts. For release APKs, set
`platforms.android.variant` to `release` and provide the existing signing identity
through all four environment variables:

- `SQGI_ANDROID_KEYSTORE`
- `SQGI_ANDROID_KEY_ALIAS`
- `SQGI_ANDROID_STORE_PASSWORD`
- `SQGI_ANDROID_KEY_PASSWORD`

Keep credentials outside the manifest. Preserve the key across releases so
updates retain the signing identity. Package signing and publishing are separate
operations; implement only the requested deployment destination.

## More detail only when needed

In the SQGI repository, consult `docs/packaging/sqgipkg3.md` for Schema v3,
`docs/packaging/10-simple-manifests.md` for legacy v2 native recipes and locks,
`docs/packaging/android.md` for Android setup/signing, or
`docs/packaging/08-targets-and-cross-builds.md` for cross builds. The same pages are
in the public [packaging documentation](https://github.com/supercamel/sqgi/tree/master/docs/packaging).
Prefer documentation matching the installed release; confirm available options
with its CLI. Read the relevant section rather than loading the whole manual.
