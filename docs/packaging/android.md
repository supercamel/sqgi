# Android apps with sqgipkg3

Use a Linux x86-64 or ARM64 build host for an app with prebuilt libraries.
The default Android runtime uses the Squirrel interpreter. APKs and App
Bundles include compiled Squirrel bytecode, even in debug builds. You can
build without a phone or emulator.

Using `sqgipkg` with schema v1 or v2? Keep the
[legacy Android guide](legacy-android.md) handy while
[migrating](migration.md). The command flags and manifest fields differ.

## First app on Ubuntu 24.04

[Install SQGI](../index.md#build-from-source-on-linux) and check your host.

```sh
sudo apt install openjdk-21-jdk curl unzip binutils libglib2.0-bin libxml2-utils adb
sqgipkg3 setup --check --json
```

A missing tool produces a nonzero exit code. If you need the Android SDK
tools, review the [Android SDK terms](https://developer.android.com/studio/terms).
When you agree to them, run the following setup and repeat the check.

```sh
sqgipkg3 setup --accept-licenses
sqgipkg3 setup --check
```

Use the [GTK window example](examples/README.md#gtk-window). From the
directory containing `sqgipkg.json` and `src/main.nut`, build for an ARM64
phone. For an x86-64 emulator substitute `x86_64` for `arm64-v8a`.

```sh
sqgicheck src/main.nut
sqgipkg3 explain -p android -a arm64-v8a --json
sqgipkg3 check -p android -a arm64-v8a --json
sqgipkg3 build -p android -a arm64-v8a
```

The example produces
`dist-android-arm64-v8a/org.example.window-arm64-v8a-debug.apk`.
The filename uses the **application ID**, ABI and variant. An application
with a different `id` will have a different filename.

## Images, icons and translations

Use top-level `icon` for the launcher and `assets` for files your app reads.
The [Postcard example](assets.md#run-the-postcard-example) uses one SVG in
both places. Its `svg` feature enables loading the picture at runtime.
See [runtime asset paths](assets.md#load-an-image-at-runtime) for the
difference between APK archive paths and the deployed application directory.

## Setup locations and diagnostics

`setup --check` checks the host without needing a project. `check -p android`
checks a particular project. Setup stores host paths in
`~/.config/sqgipkg/android.json` under the default XDG configuration.
Use `JAVA_HOME` and `ANDROID_SDK_ROOT` to point at existing installations.
The prebuilt script example needs neither the NDK nor the emulator.

For a graphical preview on the host, install the app's desktop dependencies
and run `sqgipkg3 preview -p android`. This uses desktop GTK and isolated
XDG directories. Test touch handling, permissions and device APIs on Android.

## Bundles and ABI selection

Put these fields under `targets.android`. For instance, this fragment
selects one App Bundle containing both supported ABIs.

```json
{
  "targets": {
    "android": {
      "format": "aab",
      "arches": ["arm64-v8a", "x86_64"],
      "min_sdk": 31,
      "version_code": 2
    }
  }
}
```

| Field | Behavior |
| --- | --- |
| `format` | `apk` (default) produces one APK per selected ABI. `aab` produces one bundle. |
| `arches` | Defaults to `["arm64-v8a"]`. Omit `-a` to keep all listed ABIs. |
| `min_sdk` | The pinned GTK SDK requires at least API 31 (Android 12). The default is 31. |
| `version_code` | Positive integer, default 1. Increase it for updates. Top-level `version` sets the display version. |
| `sdk` | Ooblerg SDK release. Defaults to `noble-android-r11`. |
| `packages`, `namespaces` | Extra catalog packages and GI namespaces such as `GstApp-1.0`. |
| `permissions` | Android permissions requested in the application manifest. |
| `compiler` | Defaults to `none`. [Source builds](#selecting-sqgi-sources) also accept `native` and the deprecated `llvm`. |

After changing `format` to `aab`, run `sqgipkg3 build -p android`.
For the sample with both ABIs, the debug bundle is
`dist-android/org.example.window-multi-debug.aab`. A bundle is a distribution
artifact. Use `install --artifact` to install matching splits on a device.

## Signing

Debug builds normally create and reuse a debug keystore. To keep this state
in your workspace, set `ANDROID_USER_HOME` to a persistent ignored directory.
Unset `ANDROID_PREFS_ROOT` and `ANDROID_SDK_HOME` if they conflict with it.

For a release build, supply the existing signing identity through the
environment. Store the keystore and passwords outside the manifest and
source control. The four variables are `SQGI_ANDROID_KEYSTORE`,
`SQGI_ANDROID_KEY_ALIAS`, `SQGI_ANDROID_STORE_PASSWORD` and
`SQGI_ANDROID_KEY_PASSWORD`.

```sh
sqgipkg3 check -p android --release
sqgipkg3 build -p android --release
```

`--release` changes the variant. The manifest still determines APK or AAB.
Keep the signing identity consistent across updates.

## Deploying and updating an app

On a Linux x86-64 host with access to `/dev/kvm`, add the optional emulator
after accepting the SDK terms. The shared emulator uses port 5564 by default.

```sh
sqgipkg3 setup --emulator --accept-licenses
sqgipkg3 emulator --headless
adb devices
sqgipkg3 deploy -a x86_64 --serial emulator-5564
sqgipkg3 logs --serial emulator-5564 --logs-once
```

For a phone, enable USB debugging and substitute its serial from `adb devices`
and its ABI. Device commands select Android automatically. `deploy` builds,
installs and launches the app. `run` launches an existing installation.

With a debug build on the device, use `sync` for a single update or `watch`
to repeat updates after edits. Both restart the Android process. Stop the
watcher before using `reset` to discard overrides and return to the packaged
scripts. Changes to the runtime, native dependencies or permissions need a
new deployment.

```sh
sqgipkg3 sync --serial emulator-5564
sqgipkg3 watch --serial emulator-5564
```

To install the existing bundle or stop the emulator, use the corresponding
command below.

```sh
sqgipkg3 install --serial emulator-5564 --artifact dist-android/org.example.window-multi-debug.aab
sqgipkg3 emulator --stop
```

## Native recipes

For a prebuilt project library set `native[].packages.android`. Limit
Android-only recipes with `"platforms": ["android"]`. Query the catalog with
`sqgipkg3 packages -p android -a arm64-v8a`. Libraries and GI metadata must
match the target ABI. Use `gi.strategy` of `auto` or `target` for Android.

For native source recipes check the host with `sqgipkg3 setup --native --check`.
On supported Linux x86-64 hosts, `sqgipkg3 setup --native --accept-licenses`
adds native build tools and the NDK. Install the build system and tools
required by each project. A native app's `entry.android` object identifies
the `library` and startup `symbol`, with an optional `shutdown` symbol.
See the [native entry ABI](legacy-android.md#native-application-entry) for
the callback signatures. The legacy manifest syntax there applies to v1/v2.

## Selecting SQGI sources

Omit `runtime` for the prebuilt interpreter. To build SQGI with the NDK,
choose a local checkout with `runtime.source` or a Git revision with
`runtime.sqgi`. Android source builds also default to the interpreter.

Set `targets.android.compiler` to `"native"` for the experimental handwritten
typed kernels and bytecode JIT. The packager selects the emitter for each ABI
and records it in the build metadata. No LLVM runtime package is needed.
This example enables both compilers on both ABIs.

```json
{
  "runtime": { "source": "../sqgi" },
  "targets": { "android": { "compiler": "native", "arches": ["arm64-v8a", "x86_64"] } }
}
```

With a compiler selected, `runtime.jit` defaults to `true`. Set it to `false`
to keep typed kernels and interpret bytecode. An explicit `true` with the
default `"none"` compiler is an error for Android source builds.

The deprecated `"llvm"` setting still selects `compiler-llvm18` and bundles
`libLLVM.so`. To migrate, select `"native"` and use a revision of SQGI with
Android native backend support. Regenerate any dependency lock, rebuild and
test the app on the intended device.
