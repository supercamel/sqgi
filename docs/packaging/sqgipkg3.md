# Packaging With sqgipkg3 (Schema v3)

`sqgipkg3` is the clean-break v3 CLI and manifest format for packaging SQGI
Squirrel applications and native C/C++/Vala GTK applications for Linux
(AppImage), Windows (directory or NSIS installer), and Android (APK or AAB).

The legacy `sqgipkg` CLI (schema v1/v2) remains available alongside `sqgipkg3`
for existing manifests. To upgrade an existing v1/v2 manifest, run:

```sh
sqgipkg3 migrate            # preview v3 JSON on stdout
sqgipkg3 migrate --write    # rewrite sqgipkg.json in place
```

## Quick Start

Initialize a v3 manifest in your project directory:

```sh
sqgipkg3 init gtk4          # templates: minimal, gtk4, multiplatform, native
sqgipkg3 check --json       # validate manifest and host prerequisites
sqgipkg3 explain --json     # inspect resolved build configuration
sqgipkg3 build              # build for the host or sole declared target
```

Target a specific platform or architecture:

```sh
sqgipkg3 build -p linux -a x86_64
sqgipkg3 build -p windows
sqgipkg3 build -p android -a arm64-v8a
sqgipkg3 build -p android -a x86_64
```

## CLI Commands

| Command | Purpose |
| --- | --- |
| `sqgipkg3 build` | Build package(s) (default command) |
| `sqgipkg3 check` | Validate v3 manifest and host prerequisites (`--json` supported) |
| `sqgipkg3 explain` | Show resolved build configuration (`--json` supported) |
| `sqgipkg3 init [template]` | Create a v3 `sqgipkg.json` (`minimal`, `gtk4`, `multiplatform`, `native`) |
| `sqgipkg3 migrate [file]` | Convert a v1/v2 `sqgipkg.json` to v3 (`--write` to save) |
| `sqgipkg3 clean` | Remove project build and dist directories |
| `sqgipkg3 packages` | List Ooblerg catalog packages as JSON |
| `sqgipkg3 preview` | Run the app on desktop with isolated XDG data dirs |
| `sqgipkg3 setup` | Check or install Android toolchain (`--check`, `--emulator`, `--accept-licenses`) |
| `sqgipkg3 emulator` | Start/stop shared Android emulator (`--headless`, `--stop`) |
| `sqgipkg3 deploy / watch / sync` | Build, install, and live-sync on Android |
| `sqgipkg3 install / run / logs / reset` | Android device lifecycle commands |

Common flags: `-m/--manifest`, `-p/--platform <linux|windows|android>`,
`-a/--arch <arch>`, `-o/--output <dir>`, `--release`, `--serial`,
`--offline`, `--refresh`, `--locked`, `--write-lock`, `--json`,
`-v/--verbose`, `--keep-staging`.

## Schema v3 Manifest

Schema v3 is strict (unknown fields are rejected) and uses one canonical
spelling per concept. The JSON Schema is shipped at
`tools/sqgipkg3.schema.json`.

### Multiplatform Squirrel App Example

```json
{
  "schema_version": 3,
  "name": "My App",
  "id": "org.example.myapp",
  "version": "1.0.0",
  "entry": "src/main.nut",
  "icon": "assets/icon.svg",
  "features": ["gtk4", "adwaita", "svg"],
  "assets": ["assets"],
  "gtk": {
    "dark": true
  },
  "targets": {
    "linux": {
      "arches": ["x86_64", "aarch64"],
      "baseline": "ubuntu-24.04",
      "desktop": {
        "categories": ["Utility"]
      }
    },
    "windows": {
      "format": "installer",
      "installer": {
        "side_by_side": true
      }
    },
    "android": {
      "arches": ["arm64-v8a", "x86_64"],
      "format": "apk",
      "min_sdk": 31,
      "version_code": 1,
      "namespaces": ["GstApp-1.0"]
    }
  }
}
```

### Installed Squirrel modules

With SQGI 0.3.17 or later, install a Squirrel module on the build machine and
list its name in the top-level `modules` array. For example, a program using
`local S = import("squeeze.nut")` can use this manifest.

~~~json
{
  "schema_version": 3,
  "name": "Counter",
  "id": "org.example.counter",
  "entry": "main.nut",
  "modules": ["squeeze"]
}
~~~

The packager reads `share/sqgi/squeeze/squeeze.nut` and compiles the module's
Squirrel sources, including dynamically imported siblings, into the app.
Keep module directories dedicated to distributable scripts. Declare other
Squirrel libraries separately. Native libraries, typelibs and data files
use the existing platform package and asset settings. Check the resolved
list with `sqgipkg3 explain --json`.

### Features

| Feature | Linux (Debian/AppImage) | Windows (Ooblerg) | Android (`noble-android-r10`) |
| --- | --- | --- | --- |
| `gtk4` | GTK 4 + `librsvg2-common` (SVG loader) | `gtk4` + `librsvg` + `adwaita-icon-theme` | `sqgi-android-runtime` (GTK 4) |
| `adwaita` | `libadwaita-1-dev` (build-only) + `libadwaita-1-0` | `libadwaita` + `gsettings-desktop-schemas` | *(no Android package; omit or provide native recipe)* |
| `svg` | `librsvg2-common` | `librsvg` | `media-librsvg` (`libpixbufloader-svg.so` + `svg.cache`) |
| `gee` | `libgee-0.8-dev` (build-only) + `libgee-0.8-2` | `libgee` | `extras-libgee` (`Gee-0.8.typelib`) |
| `gtksourceview5` | `libgtksourceview-5-dev` (build-only) + `libgtksourceview-5-0` + `-common` | `gtksourceview5` | `extras-gtksourceview5` (`GtkSource-5.typelib`) |
| `gstreamer` | GStreamer 1.0 runtime & plugins | GStreamer 1.0 | GStreamer (`media-*`) |
| `gdk-pixbuf` | `gdk-pixbuf` loaders | `gdk-pixbuf` loaders | `gdk-pixbuf-runtime` |
| `soup3` | `libsoup-3.0` | `libsoup3` | `extras-libsoup3` |

### Native Entry Apps and Native Modules

`sqgipkg3` supports both Squirrel entry apps (`"entry": "src/main.nut"`) and
native C/C++/Vala entry apps (`"entry": { "type": "native", "project": "...", "executable": "..." }`).

```json
{
  "schema_version": 3,
  "name": "My Native GTK4 App",
  "id": "org.example.nativegtk",
  "version": "1.0.0",
  "entry": {
    "type": "native",
    "project": "myapp",
    "executable": "src/myapp"
  },
  "icon": "data/icons/hicolor/scalable/apps/org.example.nativegtk.svg",
  "features": ["gtk4", "adwaita"],
  "native": [
    {
      "name": "myapp",
      "dir": ".",
      "build_system": "meson",
      "host_tools": ["valac", "blueprint-compiler"],
      "install_to_staging": true
    }
  ],
  "targets": {
    "linux": {
      "arches": ["x86_64"],
      "build_packages": ["libxml2-dev"],
      "deb_packages": ["libxml2"]
    },
    "windows": {
      "format": "dir"
    }
  }
}
```

Key `native[]` capabilities in v3:

- `platforms`: restrict a native entry to specific platforms (for example,
  `"platforms": ["android"]` for an Android-only GI package such as a background
  worker service).
- `host_tools`: host binaries checked during `sqgipkg3 check` and before
  building (for example, `valac`, `blueprint-compiler`, `scdoc`).
- `install_to_staging`: runs `meson install --destdir` or `cmake --install` and
  merges `glib-2.0/schemas`, `icons`, `locale`, and app data into the staged
  AppDir or Windows bundle (defaults to `true` for Meson/CMake native entry
  projects).
- `targets.linux.build_packages`: `-dev` packages installed into the private
  build sysroot/SDK only and never staged into the runtime AppImage.
- `targets.android.namespaces`: additional GI namespaces (such as
  `"GstApp-1.0"`) included in the Android typelib closure alongside imported
  namespaces.
- SVG icons are automatically rasterized to 256×256 PNG via `GdkPixbuf` for
  AppImage `.DirIcon` compatibility.

## Android SDK Default

`sqgipkg3` defaults to **`noble-android-r10`** from `https://ooblerg.xyz`. Override
it only when pinning an older release via `targets.android.sdk`.
