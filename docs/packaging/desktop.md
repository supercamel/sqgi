# Linux and Windows with sqgipkg3

Start with the [GTK window](examples/README.md#gtk-window) for a desktop
application or the [console greeting](examples/README.md#console-greeting)
for a command-line tool. Both manifests describe two Linux architectures
and one Windows target. Choose a platform on each invocation.

## Linux AppImages

On Ubuntu install download support with
`sudo apt install gir1.2-soup-3.0 glib-networking ca-certificates`.
Run the check on a Linux host. With both architectures in
`targets.linux.arches`, the first command shows both configurations.
The other two select just the ARM64 build.

```sh
sqgipkg3 explain -p linux --json
sqgipkg3 check -p linux -a aarch64
sqgipkg3 build -p linux -a aarch64
```

Omit `-a` to build all declared Linux architectures. Look in
`dist-linux-x86_64/` and `dist-linux-aarch64/` by default. On a matching
host, run the AppImage from a directory outside the source tree to check
that the packaged files suffice.

| `targets.linux` field | Meaning |
| --- | --- |
| `arches` | One or both of `x86_64` and `aarch64`. |
| `baseline` | `ubuntu-24.04` (default, noble) or `ubuntu-22.04` (jammy). Selects the Ubuntu package suite. Test on the oldest OS you support. |
| `packages` | Extra Ooblerg packages. |
| `deb_packages` | Ubuntu runtime packages. The packager treats `-dev` packages as build inputs. |
| `build_packages` | Development packages for the private build sysroot only. |
| `desktop` | Optional `comment`, `categories` (array of strings) and `terminal` (boolean) for the desktop entry. |

For native source builds, install the project's build tools and the target
compiler. Cross-compiling C and C++ from Ubuntu x86-64 to ARM64 commonly
requires `gcc-aarch64-linux-gnu` and `g++-aarch64-linux-gnu`. Let the
packager prepare its private sysroot and cross files.

## Windows directories and installers

Windows output targets x86-64. A Linux cross build and a native Windows
build both use Ooblerg packages. For a portable application, set
`targets.windows.format` to `"dir"` and distribute the entire application
directory. Set `console` to `true` for standard terminal I/O.

```sh
sqgipkg3 explain -p windows --json
sqgipkg3 check -p windows
sqgipkg3 build -p windows
```

The default `"installer"` format uses NSIS. Check for Python 3 and
`makensis` on your build host. The [GTK sample](examples/README.md#gtk-window)
uses this format. The following fragment adds shortcuts and a license page.
Supply a real `LICENSE.txt` beside the manifest.

```json
{
  "targets": {
    "windows": {
      "format": "installer",
      "installer": {
        "license": "LICENSE.txt",
        "desktop_shortcut": true,
        "start_menu_shortcut": true,
        "start_menu_folder": "Gallery"
      }
    }
  }
}
```

Other installer keys include `name`, `install_dir`, `icon`, `header`,
`welcome`, `autostart` and `side_by_side`. Additional Ooblerg packages
go in `targets.windows.packages`. Inspect the package catalog with
`sqgipkg3 packages -p windows`. The default output is
`dist-windows-x86_64/`. Test the installed application independently
of the staged directory.

For a source build of SQGI itself, see the
[Windows build instructions](../index.md#build-windows-from-source-with-ooblerg)
and the [Ubuntu cross-compiler setup](08-targets-and-cross-builds.md#ubuntu-2404-to-windows-x86_64).

## GTK settings

Set `features` to `["gtk4"]` for a GTK application. Top-level `gtk` accepts
`theme`, `icon_theme`, `font`, `dark` and `backend`. Use `targets.windows.gtk`
for Windows-specific preferences. See [GTK themes and application CSS](assets.md#gtk-themes-and-application-css)
for the dark preference, theme installation and scoped styling. Keep the system font
unless a specific font is part of your app. Windows font entries take a
`from` path and a `name` for the registry. A theme preference alone does
not supply theme files. Verify icons, image loading, text rendering and
translations on a machine without your development environment.

## Runtime selection

For a Squirrel application, omit `runtime` to use the prebuilt SQGI runtime.
The published package has its own version. Updating your local CLI alone
does not change the version inside that package.

For a desktop runtime built from source, use `runtime.source` for a local
checkout or `runtime.sqgi` for an existing Git ref. For example, this
fragment builds from a sibling checkout with the bytecode JIT enabled.

```json
{
  "runtime": { "source": "../sqgi", "jit": true }
}
```

`runtime.jit` controls bytecode compilation. See the
[compiler build options](../kernels/README.md#build-and-run) for the separate
typed kernel backend. Android has [additional requirements](android.md#selecting-sqgi-sources)
for source runtimes.

## Native entry apps and native modules

For a standalone C, C++ or Vala executable use `sqgipkg3 init native`.
Match `entry.project` to a project in `native` and set `entry.executable`
to its output path relative to the build tree. This example expects a Meson
project in `native/` that builds `src/viewer`.

```json
{
  "schema_version": 3,
  "name": "Viewer",
  "id": "org.example.viewer",
  "features": ["gtk4"],
  "entry": { "type": "native", "project": "viewer", "executable": "src/viewer" },
  "native": [
    { "name": "viewer", "dir": "native", "build_system": "meson",
      "host_tools": ["valac"], "install_to_staging": true }
  ],
  "targets": {
    "linux": { "arches": ["x86_64"], "build_packages": ["libxml2-dev"], "deb_packages": ["libxml2"] },
    "windows": { "format": "dir" }
  }
}
```

For a **Squirrel app that imports a native library**, keep the script as
`entry` and add a separate native project. This fragment describes a local
project that supplies `import("Meter", "1.0")`. Match the namespace, version
and library to your build outputs.

```json
{
  "native": [
    { "name": "meter", "dir": "native/meter", "build_system": "meson",
      "gi": { "namespace": "Meter", "version": "1.0", "library": "meter", "strategy": "auto" } }
  ]
}
```

- Use `dir` for local code or `repo` and `ref` for a source revision.
  Supported build systems are `meson`, `cmake` and `custom`.
- `platforms` limits a recipe to selected platforms. `host_tools` lists
  programs that `check` and `build` require on the host. `depends_on`
  orders related projects.
- For a Meson or CMake **entry** project, `install_to_staging` defaults to
  true. Its install step stages runtime data such as schemas, icons, locales
  and app data. Enable this explicitly for another recipe that needs it.
- Use the project's `packages` object to select a prebuilt dependency by
  platform. A package name for an Android library belongs in
  `native[].packages.android`. See [Android native recipes](android.md#native-recipes)
  for ABI and typelib constraints.
