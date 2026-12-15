# SQGI Documentation

SQGI runs Squirrel scripts and connects them to GLib, GObject and native
libraries through GObject Introspection. Use `async` and `await` for
asynchronous work, typed kernels for computation, and `sqgipkg3` to ship
Linux AppImages, Windows applications and Android packages.

[What's new in v0.3.21-alpha](releases/v0.3.21-alpha.md) ·
[Release history](releases/README.md) ·
[Package your first app](packaging/README.md)

## Start Here

* [Build with a coding agent](agents.md) includes the SQGI skill, local checks and hands-on practice tasks.
* [Proofsheet](https://github.com/supercamel/sqgi/tree/master/apps/proofsheet) is a complete Squirrel CLI for making photo contact sheets.
* [Language tutorial](language/00-chapter-map.md): learn Squirrel as SQGI uses
  it, including async and GObject integration.
* [API reference](api/README.md): look up SQGI runtime helpers such as
  `import`, `sqgi.Task`, `sqgi.sleep`, JSON helpers, and GObject helpers.
* [GI reference](gi_docs/index.md): browse generated SQGI-facing maps for
  installed GObject Introspection namespaces and their import names.
* [Static analysis](sqgicheck.md): check Squirrel syntax, GI API use,
  properties, signals, and local imports without executing the program.
* [Recipes](recipes/glib.md): practical cookbooks for GLib, Gio, GTK 4,
  GStreamer, libsoup, and GdkPixbuf.
* [Packaging with sqgipkg3](packaging/README.md) includes [example apps](packaging/examples/README.md),
  a [guide to images, translations, icons and themes](packaging/assets.md),
  the [schema v3 reference](packaging/sqgipkg3.md), and a
  [migration guide for existing projects](packaging/migration.md).
* [Android apps](packaging/android.md) covers host setup, APKs, App Bundles and device deployment.
* [Typed kernels](kernels/README.md) covers numerical code and parsing Squirrel strings.

## Quick Start On Windows

The easiest way to try SQGI on Windows is with Ooblerg.

1. Go to https://ooblerg.xyz/ and install the Ooblerg app.
2. Open Ooblerg and install `sqgi`.
3. Install any libraries your script needs, such as `gtk4`, `gstreamer`,
   `libsoup`, or `gdk-pixbuf`.
4. Open a new command prompt or PowerShell window.
5. Write a `.nut` script in any text editor, such as VS Code or Notepad.
6. Run it with `sqgi`.

Save this as `hello.nut`:

```squirrel
local GLib = import("GLib")

print("Hello from SQGI\n")
print("Home directory: " + GLib.get_home_dir() + "\n")
```

Run it:

```bat
sqgi hello.nut
```

For a GTK 4 script, install `gtk4` in Ooblerg and save this as `hello_gtk.nut`:

```squirrel
local Gtk = import("Gtk", "4.0")

local app = Gtk.Application.new("org.example.sqgi.hello", 0)

app.connect("activate", function() {
    local win = Gtk.ApplicationWindow.new(app)
    win.title = "Hello SQGI"
    win.set_default_size(360, 180)

    local button = Gtk.Button.new_with_label("Hello from SQGI")
    win.set_child(button)
    win.present()
})

app.run(0, null)
```

Run it:

```bat
sqgi hello_gtk.nut
```

## Build From Source On Linux

On Ubuntu/Debian-style systems, clone the repository and install the build
dependencies:

```sh
git clone https://github.com/supercamel/sqgi.git
cd sqgi

sudo apt install cmake build-essential pkg-config \
  libglib2.0-dev libgirepository1.0-dev libffi-dev libcairo2-dev
```

Fresh desktop builds use the handwritten bytecode JIT and kernel compiler on
x86-64 and Linux ARM64. Both LLVM backends are deprecated. See the
[compiler options](kernels/README.md#build-and-run) to migrate a cached build.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

build/sqgi --version
build/sqgicheck --version
```

Install the runtime and packaging tools for your user:

```sh
cmake --install build --prefix "$HOME/.local"
export PATH="$HOME/.local/bin:$PATH"
hash -r
```

For a system-wide installation, use
`sudo cmake --install build --prefix /usr/local` instead.

Run a script from the source checkout:

```sh
build/sqgi my_script.nut
```

After installing, you can run scripts directly with:

```sh
sqgi my_script.nut
```

## Build Windows from source with Ooblerg

Use PowerShell, Git, and Python 3. The SDK helper downloads verified Ooblerg
packages, including the native GCC toolchain.

```powershell
$sdk = Join-Path $PWD 'build-ooblerg-sdk'
$cache = Join-Path $PWD 'build-ooblerg-cache'
python tools/prepare-windows-sdk.py --root $sdk --cache $cache
$prefix = "$sdk/mingw64"
$env:PATH = "$prefix/opt/git/cmd;$prefix/bin;$env:PATH"
$env:PKG_CONFIG_LIBDIR = "$prefix/lib/pkgconfig;$prefix/share/pkgconfig"
$env:GI_TYPELIB_PATH = "$prefix/lib/girepository-1.0"
cmake -S . -B build-windows -G Ninja -DCMAKE_BUILD_TYPE=Release `
  "-DCMAKE_PREFIX_PATH=$prefix" `
  -DCMAKE_INSTALL_PREFIX=C:/sqgi
cmake --build build-windows
cmake --install build-windows
```

Windows dependencies use Ooblerg's fixed `/mingw64` target prefix on both hosts.
For Ubuntu 24.04 cross compilation, use `prepare-windows-sdk.py --cross` with
the host MinGW compiler; see the [cross-build guide](packaging/08-targets-and-cross-builds.md).


## Tiny Async Example

```squirrel
local GLib = import("GLib")
local Gio  = import("Gio")

local loop = GLib.MainLoop.new(null, false)

async function main() {
    local file = Gio.File.new_for_path("README.md")
    local result = await file.load_contents_async(null)
    print(result[0])
    loop.quit()
}

main().catch(function(e) {
    print("error: " + e + "\n")
    loop.quit()
})

loop.run()
```

Run it:

```sh
sqgi my_script.nut
```

That is ordinary Squirrel calling native Gio async APIs. No generated bindings,
no per-library glue, and no blocking file read.

## Check Before You Run

`sqgicheck` statically checks an entry point and its literal local imports
without executing the program:

```sh
sqgicheck --summary my_script.nut
```

It reports Squirrel syntax errors, unknown GI APIs, wrong argument counts,
invalid GObject properties and signals, and mistakes across statically known
local-module exports. Text diagnostics include source locations and spelling
suggestions; JSON output and stable exit statuses are available for editor and
CI integration. See [Static Analysis With sqgicheck](sqgicheck.md) for the
complete workflow and command reference.

## Package An App

For a new project with `main.nut`, create a schema v3 manifest once.

```sh
sqgipkg3 init minimal
```

Edit `name`, `id` and `entry` in `sqgipkg.json`. Choose the same target for
each command. This example builds a Linux x86-64 AppImage.

```sh
sqgipkg3 explain -p linux -a x86_64 --json
sqgipkg3 check -p linux -a x86_64
sqgipkg3 build -p linux -a x86_64
```

For a Windows build use `-p windows` in place of `-p linux -a x86_64`.
See [Linux and Windows](packaging/desktop.md) for portable directories
and installers, or [Android](packaging/android.md) for APKs and App Bundles.
For an existing v1 or v2 manifest, [preview the migration](packaging/migration.md)
before changing the file.
