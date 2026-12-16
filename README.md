# SQGI

<p align="center">
  <img src="images/sqgi_logo.png" alt="SQGI logo" width="180">
</p>

<p align="center">
  <strong>Native applications in Squirrel. Direct GI bindings. Modern async. Handwritten JIT and kernel compiler. One-command packaging.</strong>
</p>

SQGI is a compact native application runtime built around **Squirrel**, **GLib**, and
**GObject Introspection**.

It lets you write high-level scripts that call real native libraries directly:
GTK 4, Gio, GStreamer, libsoup, GdkPixbuf, Cairo, and any other library that
publishes GI metadata. There is no generated binding layer for every API.

When ordinary scripting is not fast enough, SQGI provides a **bytecode JIT** for
eligible Squirrel code and **typed native kernels** for compute-heavy hot paths.
When the application is ready to ship, `sqgipkg3` turns it into Linux
AppImages, Windows installers, and Android APKs/App Bundles with the runtime and native dependencies
bundled alongside it.

The idea is simple:

> **Keep scripting pleasant, stay close to the native platform, make hot code
> fast, and treat deployment as part of the development workflow.**

[Documentation](https://sqgi.readthedocs.io/en/latest/) ·
[Release notes](docs/releases/README.md) ·
[Discord](https://discord.gg/krVe8U9wGm)

---

[Coding agents](docs/agents.md) · [SQGI skill](skills/sqgi/SKILL.md) · [Proofsheet CLI](apps/proofsheet/README.md) · [llms.txt](llms.txt)

## Why SQGI?

SQGI sits between heavyweight application platforms and writing an entire
application in C or C++.

- **Native APIs without hand-written bindings** — import GI namespaces directly.
- **Small dynamic language** — Squirrel provides closures, classes, exceptions,
  modules, tables, arrays, 64-bit integers, and double-precision floats.
- **Modern async** — native Gio-style async APIs integrate with `async` / `await`.
- **Native-speed hot paths** — the bytecode JIT accelerates eligible Squirrel
  code, while typed kernels provide a predictable high-performance compute path.
- **Static analysis** — `sqgicheck` catches definite Squirrel/GI mistakes without
  executing the application.
- **Native extensions stay native** — expose C, C++, or Vala code through
  GObject Introspection and import it like any other library.
- **Embeddable** — use SQGI as an interpreter or embed it into a native program.
- **Deployment is built in** — package scripts, typelibs, native libraries,
  plugins, themes, runtime data, AppImages, Windows NSIS installers, and Android APKs/App Bundles with
  `sqgipkg3` (and the GTK 4 `sqgipkg-gui` studio).

SQGI is a good fit for desktop tools, media software, engineering applications,
scientific utilities, hardware front ends, automation, networking tools, and
scriptable native applications.

---

## A 60-second example

Save this as `hello.nut`, then run `sqgi hello.nut README.md` from the repository
root. This is ordinary Squirrel calling a native Gio async API:

```squirrel
#!/usr/bin/env sqgi

local GLib = import("GLib")
local Gio  = import("Gio")

local loop = GLib.MainLoop.new(null, false)
local path = vargv.len() > 0 ? vargv[0] : "README.md"

async function main() {
    local file = Gio.File.new_for_path(path)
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

There is no generated Gio wrapper here. SQGI reads GI metadata at runtime,
marshals the call, and exposes the native async operation as an awaitable method.

---

## Native GTK applications

```squirrel
#!/usr/bin/env sqgi

local Gtk = import("Gtk", "4.0")

local app = Gtk.Application.new("org.example.sqgi.hello", 0)

app.connect("activate", function() {
    local win = Gtk.ApplicationWindow.new(app)
    win.title = "Hello SQGI"
    win.set_default_size(420, 220)

    local button = Gtk.Button.new_with_label("Hello from SQGI")

    button.connect("clicked", function() {
        print("clicked\n")
    })

    win.set_child(button)
    win.present()
})

app.run(0, null)
```

This creates a native GTK window directly from Squirrel through GObject
Introspection.

---

## Performance

The following historical results use the deprecated LLVM JIT on a
[50-case suite](benchmarks/README.md). See the current benchmark suite for
instructions to measure the handwritten JIT on your machine.

- **1.77× faster** than **Node.js 26.14.0** (geometric mean; faster on 43/50 cases, within 10% on 48/50)
- **2.15× faster** than **GJS 1.80.2** (geometric mean; faster on 41/50 cases)
- **29.3× faster** than **Python 3.12.2** (geometric mean; faster on 49/50 cases)
- **0.83×** the speed of optimized **native C++** (geometric mean; 0.95× median; matching or beating C++ on 20/50 cases)

SQGI has two complementary high-performance execution paths.

### Bytecode JIT for ordinary Squirrel

SQGI uses its handwritten JIT by default on x86-64 (including Windows) and
Linux ARM64. The compiler turns eligible hot functions and
loops into native code. The JIT retains Squirrel's dynamic behavior with guards and interpreter fallback when an
optimization does not apply.

Numeric loops, string and array algorithms, and repeated object operations run
as native code while the rest of the application keeps Squirrel’s dynamic APIs
and GI integration.

### Typed kernels

For code where explicit types and predictable native execution are desirable,
SQGI also provides a small typed kernel language with:

- functions
- structs
- typed classes
- fixed-size local arrays and runtime-sized array parameters
- branches and loops
- math intrinsics
- native code generation on x86-64 and on ARM64 for Linux and Android

Kernels are called from Squirrel through `sqgi.kernel` and work independently of
the ordinary bytecode JIT. The [kernel build guide](docs/kernels/README.md#build-and-run)
explains how to select each compiler independently.

### Historical LLVM benchmark summary (50 cases)

Five-round medians on an Intel i7-12700 running Linux x86-64, comparing ordinary
Squirrel (SQGI LLVM JIT) against Node.js 26.14.0, GJS 1.80.2, Python 3.12.2, and
optimized native C++ (`g++ 13.3.0 -O3 -march=native`).

| Baseline | SQGI faster (of 50) | Within 10% (of 50) | Geometric mean speedup | Median speedup |
|---|---:|---:|---:|---:|
| Node.js 26.14.0 | 43 | 48 | 1.77× | 1.48× |
| GJS 1.80.2 | 41 | 44 | 2.15× | 2.03× |
| Python 3.12.2 | 49 | 50 | 29.32× | 38.06× |
| Native C++ (`-O3 -march=native`) | 20 | 26 | 0.83× | 0.95× |

### Selected benchmark results

**Nanoseconds per loop iteration; lower is better.** All SQGI rows below are
ordinary Squirrel executed by the LLVM JIT.

| Workload | SQGI | Node.js | GJS | Python | Native C++ |
|---|---:|---:|---:|---:|---:|
| Direct function call (`direct_call`) | 3.23 | 4.04 | 3.90 | 91.14 | 3.89 |
| Branching function call (`branch_call`) | 2.86 | 3.17 | 2.95 | 67.27 | 2.81 |
| Dynamic member ops (`dynamic_member`) | 6.40 | 29.20 | 22.80 | 277.92 | 32.54 |
| Vec3 recurrence (`vector`) | 9.00 | 123.02 | 151.90 | 1,831.26 | 9.02 |
| 3×3 matrix recurrence (`matrix`) | 5.10 | 7.49 | 15.00 | 361.95 | 5.91 |
| Mandelbrot escape (`mandelbrot`) | 17.70 | 34.46 | 23.75 | 690.47 | 21.28 |
| Bitwise CRC-32 (`bitwise_crc32`) | 43.30 | 192.21 | 507.70 | 5,641.23 | 35.23 |
| Expression eval (`shunting_yard_eval`) | 62.65 | 238.60 | 335.00 | 2,981.04 | 58.91 |
| String split & join (`string_split_join`) | 60.70 | 113.35 | 225.80 | 200.58 | 156.66 |
| BFS grid path (`bfs_grid_path`) | 119.60 | 226.96 | 361.30 | 6,495.94 | 117.10 |
| Regex NFA match (`regex_nfa_match`) | 313.45 | 929.36 | 1,205.05 | 14,014.83 | 272.56 |
| Hash-table churn (`hash_table_churn`) | 638.65 | 124.29 | 257.40 | 634.53 | 156.30 |

*Where SQGI currently trails Node.js:* dynamic table-allocation and
JSON-style parsing workloads (`hash_table_churn` and `json_mini_parse`) are the
two cases in the 50-benchmark suite where Node.js is substantially faster.

<details>
<summary><strong>Benchmark methodology</strong></summary>

These are warm microbenchmarks; application performance depends on the workload,
data representation, and batching. Measurements were taken on 2026-12-08 with:

- one pinned CPU (`--cpu 0`)
- 5 rounds, 20,000 base iterations (scaled per case in `benchmarks/manifest.json`), 5 warmups
- JIT threshold of 1
- compilation excluded from timed regions
- all 50 checksums matched across all 5 runtimes
- Release build (`-O3`), no LTO or PGO
- GCC 13.3.0 for C++ with `-O3 -fno-fast-math -ffp-contract=off -march=native`

The native C++ baseline uses typed fixed fields and arrays, growing
`std::vector` where appropriate, and `std::unordered_map` for dynamic
string-key workloads.

Raw data and reproduction material:

- [50-case cross-runtime benchmark suite](benchmarks/README.md)
- [Raw 50-case results (2026-12-08)](demo/benchmarks/results/runtime-benchmarks-2026-12-08.json)
- [Full typed kernel benchmark suite](demo/benchmarks/kernels/README.md)

</details>

### Build with the handwritten compilers

On x86-64 and Linux ARM64, the default desktop build enables both the bytecode
JIT and the native kernel compiler. Install the normal build dependencies and run

```sh
cmake -S . -B build

cmake --build build -j"$(nproc)"
```

Run a kernel demo:

```sh
build/sqgi demo/kernels/geometry.nut
```

See [docs/kernels/README.md](docs/kernels/README.md) for the kernel language,
Squirrel API, platform support, deployment requirements, and more examples.

---

## Native libraries, directly

Any installed introspected namespace can be imported at runtime:

```squirrel
local GLib   = import("GLib")
local Gio    = import("Gio")
local Gtk    = import("Gtk", "4.0")
local Gst    = import("Gst")
local Soup   = import("Soup")
local Pixbuf = import("GdkPixbuf")
```

SQGI handles common GI shapes including:

- functions and methods
- constructors
- properties
- signals
- callbacks
- out parameters
- `GError`
- `GValue`
- `GVariant`
- byte arrays
- boxed values
- native ownership conventions

That means a large native API surface becomes available without maintaining a
separate language binding for every library version.

---

## Async / await

Gio-style `_async` / `_finish` API pairs are exposed as awaitable methods.

```squirrel
local Gio = import("Gio")

async function read_text(path) {
    local file = Gio.File.new_for_path(path)
    local result = await file.load_contents_async(null)
    return result[0]
}
```

Inside an async function, `sqgi.all` waits for several tasks together:

```squirrel
async function read_project_files() {
    return await sqgi.all([
        read_text("README.md"),
        read_text("LICENSE")
    ])
}
```

Other helpers include `sqgi.sleep`, `sqgi.race`, and `.then()` / `.catch()`
chaining.

---

## Editor support

Syntax highlighting for `.nut` scripts and `.sqk` kernels is included for
**VS Code, Vim, and GtkSourceView**.

- **VS Code:** highlighting, bracket matching, document formatting, and
  format-on-save. The formatter runs inside the extension.
- **Vim:** a native syntax package covering SQGI Squirrel and typed kernels.
- **GtkSourceView 4/5:** language definitions plus an async formatting adapter
  and a runnable GTK editor demo.
- **`sqgifmt`:** the shared formatter for the command line and CI.

See the [editor setup guide](editors/README.md) for installation, VS Code
format-on-save settings, Vim setup, and GtkSourceView integration. The VS Code
extension is currently installed from a locally built VSIX.

---

## Static analysis with `sqgicheck`

`sqgicheck` checks SQGI source **without executing it**.

It compiles the source with SQGI's bundled Squirrel compiler and abstractly
interprets the resulting bytecode against the same GI metadata used by the
runtime.

For example:

```text
main.nut:8:6: error SQGI102: Gio.File has no method 'get_paht'
  help: did you mean 'get_path'?
```

Run it directly:

```sh
sqgicheck main.nut
sqgicheck --summary main.nut
sqgicheck --format=json main.nut
```

Literal local imports such as `import("lib/helpers.nut")` are checked
recursively by default, and statically known exports can flow into their
importers.

A clean check exits with status `0`; diagnostics exit with `1`; invalid CLI
usage exits with `2`, making the same tool suitable for local development and
CI.

See [docs/sqgicheck.md](docs/sqgicheck.md) for the complete guide.

---

## Packaging: from source tree to distributable app

To create, inspect, or migrate manifests with guided forms, launch **SQGI Manifest Studio**:

```bash
tools/sqgipkg-gui                 # source checkout; uses build/sqgi
sqgipkg-gui path/to/sqgipkg.json   # after installation
```

The GTK 4 editor supports Schema v3 and legacy v2 manifests, one-click v2→v3
migration, live validation, resolved build plan inspection, and package builds.
See the [Manifest Studio guide](tools/sqgipkg_gui/README.md#run).

In an existing schema v3 project run `sqgipkg3 build`. A sole declared
platform is selected automatically. Otherwise choose the platform explicitly
or use the host default (Windows on Windows, Linux elsewhere).

For a new project with `src/main.nut` and GTK 4, initialize the manifest
once, then edit `name`, `id` and `entry` in `sqgipkg.json`. The templates
create the manifest only.

```sh
sqgipkg3 init gtk4            # minimal, gtk4, multiplatform, or native
sqgipkg3 check                # validate manifest and host prerequisites
sqgipkg3 explain              # inspect resolved packages, typelibs, and targets
```

Build for a specific platform or architecture:

```sh
sqgipkg3 build -p linux
sqgipkg3 build -p linux -a aarch64
sqgipkg3 build -p windows
sqgipkg3 build -p android -a arm64-v8a
```

A multiplatform manifest produces release artifacts along the lines of:

```text
dist-linux-x86_64/MyApp.AppImage
dist-linux-aarch64/MyApp.AppImage
dist-windows-x86_64/MyApp-Setup.exe
dist-android-arm64-v8a/org.example.myapp-arm64-v8a-debug.apk
```

Use `sqgipkg3 migrate` to preview a v1/v2 conversion. Follow the
[migration checklist](docs/packaging/migration.md) before replacing the
original. The legacy `sqgipkg` CLI remains available for existing projects.

### What gets bundled?

Depending on the manifest, `sqgipkg3` can stage and resolve:

- Squirrel scripts compiled to `.cnut` bytecode
- script import paths
- application resources
- native `.so` / `.dll` libraries (including Meson/CMake native subprojects)
- GI typelibs
- GStreamer plugins
- GTK themes, icons, settings, and runtime data
- GSettings schemas
- GIO modules
- gdk-pixbuf loaders
- Debian/Ubuntu packages into private Linux sysroots
- Windows and Android Ooblerg packages
- recursive Windows DLL dependency closure
- generated Linux and Windows launchers
- AppImages, NSIS installers, and Android APKs / App Bundles

Linux dependency sysroots can be isolated from the build host, and Windows
cross-builds can prepare an Ooblerg dependency tree and recursively gather
the DLLs the final application needs.

Cross-architecture AppImage smoke tests can use QEMU user-mode/binfmt when the
matching emulator and target sysroot are available.

See:

- [sqgipkg3 (Schema v3) guide](docs/packaging/sqgipkg3.md)
- [Packaging tutorials](docs/packaging/)
- [Complete v3 examples](docs/packaging/examples/README.md)
- [Legacy sqgipkg reference](tools/README.md)

---

## Quick start

### Windows: Ooblerg

The easiest way to try SQGI on Windows is through
[Ooblerg](https://ooblerg.xyz/).

1. Install Ooblerg.
2. Install `sqgi`.
3. Install any native libraries your app needs, such as `gtk4`, `gstreamer`,
   `libsoup`, or `gdk-pixbuf`.
4. Open a terminal after Ooblerg updates your `PATH`.
5. Write a `.nut` file.
6. Run it with `sqgi`.

```bat
sqgi hello.nut
```

### Linux: build from source

On Ubuntu/Debian-style systems:

```sh
git clone https://github.com/supercamel/sqgi.git
cd sqgi

sudo apt install cmake build-essential pkg-config \
  libglib2.0-dev libgirepository1.0-dev libffi-dev libcairo2-dev

cmake -S . -B build
cmake --build build -j"$(nproc)"

build/sqgi --version
build/sqgi demo/gio/file_read.nut README.md
build/sqgicheck demo/gio/file_read.nut
```

Single-configuration generators (Makefiles and Ninja) default to an optimised
`Release` build, including when reconfiguring an existing build with an empty
build type. Use `-DCMAKE_BUILD_TYPE=Debug` for debugging or
`-DCMAKE_BUILD_TYPE=RelWithDebInfo` for optimised code with debug symbols.
Explicit build types are preserved. With multi-configuration generators, select
the configuration when building: `cmake --build build --config Release`.

**LLVM is deprecated** for both the bytecode JIT and typed kernels. CI tests
the handwritten compilers. CMake preserves existing backend choices. To migrate
an existing x86-64 or Linux ARM64 build, run

```sh
cmake -S . -B build -DSQGI_BYTECODE_JIT_BACKEND=AUTO -DSQGI_KERNEL_BACKEND=NATIVE
cmake --build build
```

On Linux x86-64, new GCC builds use threaded interpreter dispatch. Each
instruction can jump directly to the next handler. To select the switch
dispatcher, configure with `-DSQGI_THREADED_DISPATCH=OFF`.

Set `SQGI_JIT=0` to interpret a single run or configure
`-DSQ_ENABLE_JIT=OFF` to omit the bytecode JIT. Both leave typed kernels available.

Install system-wide:

```sh
sudo cmake --install build --prefix /usr/local
```

Or install for your user without sudo:

```sh
cmake --install build --prefix "$HOME/.local"
export PATH="$HOME/.local/bin:$PATH"
```

This also installs `sqgipkg3`, `sqgipkg`, `sqgipkg-gui`, and `sqgicheck`. If
your terminal resolves an older installation, run `hash -r` and check
`command -v sqgi sqgipkg3 sqgipkg`.

### Android applications

Android setup and packaging are included with SQGI. Linux x86_64 and ARM64 hosts
can build APKs using Ooblerg's prebuilt libraries (`noble-android-r11`), without
an NDK. With a full JDK 21 installed, check the host and prepare any missing
SDK tools. Run the license acceptance command only after reviewing and
agreeing to the [Android SDK terms](https://developer.android.com/studio/terms).
From a source checkout, build the included GTK example.

```sh
sqgipkg3 setup --check
sqgipkg3 setup --accept-licenses
example=$(mktemp -d)
cp -R docs/packaging/examples/window "$example/"
cd "$example/window"
sqgipkg3 check -p android -a arm64-v8a
sqgipkg3 build -p android -a arm64-v8a
```

SQGI downloads Ubuntu 24.04-pinned Android libraries from Ooblerg (including GTK 4,
libadwaita, GStreamer, librsvg, libgee, and GtkSourceView 5). ARM64 and x86_64
are supported, with Android 12/API 31 as the minimum.
Use `sqgipkg3 setup --check` to diagnose the toolchain, and
`sqgipkg3 watch --serial DEVICE_SERIAL` to live-sync app sources. See the
[Android guide](docs/packaging/android.md) for host prerequisites, SDK licence
acceptance, native modules and release signing.

Android defaults to the interpreter. For a [source runtime](docs/packaging/android.md#selecting-sqgi-sources),
set `targets.android.compiler` to `"native"` to enable the experimental
handwritten JIT and typed kernels on either ABI without bundling LLVM.
Set `runtime.jit` to `false` to use just the typed kernels.

Try [Alpine](demo/gworldscene-android/README.md), a GWorldScene demo with 3D
Mont Blanc terrain, satellite imagery and touch controls.

### Build Windows from source with Ooblerg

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
the host MinGW compiler; see the [cross-build guide](docs/packaging/08-targets-and-cross-builds.md).

The install includes the interpreter, packaging tool, static checker, embeddable
library, headers, `pkg-config` metadata, and packaging runtime/templates.

---

## Native extensions

If native code publishes GObject Introspection metadata, SQGI can call it.

A native extension might produce:

```text
native/build/libmyapp-1.0.so
native/build/MyApp-1.0.typelib
```

Then Squirrel can import it normally:

```squirrel
local MyApp = import("MyApp", "1.0")

local worker = MyApp.Worker.new()
print(worker.do_native_work("hello") + "\n")
```

This works with hand-written C/C++ GObject libraries and Vala libraries. Vala
async methods can be awaited directly when exposed through GI.

Working examples:

```text
tools/sqgipkg_tests/native_gi_project/
tools/sqgipkg_tests/native_vala_project/
```

---

## Embed SQGI in a native application

SQGI can also run inside an existing native program.

Compile against the installed library with `pkg-config`:

```sh
gcc myapp.c $(pkg-config --cflags --libs sqgi)
```

The public C entry point is
[`src/sqgi_vm.h`](src/sqgi_vm.h). Installed headers live under
`include/sqgi/`.

`sqgipkg3` can package native executable entrypoints too, so a C/C++/Vala
application can embed SQGI internally while still using the same packaging
machinery for scripts, resources, typelibs, GTK data, and native dependencies.

---

## What can you build?

A few natural fits:

- GTK 4 desktop applications
- engineering and scientific tools
- compute-heavy native utilities with typed kernels
- media players, capture tools, overlays, and GStreamer experiments
- HTTP clients, API tools, and local services
- image and graphics utilities with GdkPixbuf and Cairo
- filesystem, process, and networking tools with Gio
- hardware and embedded-system front ends
- automation that needs native OS integration
- scriptable applications with a C/C++/Vala core
- portable utilities distributed as AppImages or Windows installers

SQGI is deliberately not limited to GUI applications. GTK is one useful part of
the GI ecosystem; Gio, GStreamer, libsoup, Cairo, and custom introspected native
libraries are equally valid building blocks.

---

## Documentation and examples

| You want to... | Go here |
|---|---|
| Learn the language as SQGI uses it | [docs/language/](docs/language/) |
| Look up SQGI runtime APIs | [docs/api/README.md](docs/api/README.md) |
| Follow library-specific recipes | [docs/recipes/](docs/recipes/) |
| Browse runnable examples | [demo/](demo/) |
| Set up highlighting and formatting | [editors/README.md](editors/README.md) |
| Learn typed kernels and compiler options | [docs/kernels/README.md](docs/kernels/README.md) |
| Run cross-runtime benchmarks | [benchmarks/README.md](benchmarks/README.md) |
| Inspect kernel benchmarks | [demo/benchmarks/kernels/README.md](demo/benchmarks/kernels/README.md) |
| Package apps with `sqgipkg3` (Schema v3) | [docs/packaging/sqgipkg3.md](docs/packaging/sqgipkg3.md) |
| Learn packaging step by step | [docs/packaging/](docs/packaging/) |
| Look up packaging fields and targets | [tools/README.md](tools/README.md) |
| Learn `sqgicheck` | [docs/sqgicheck.md](docs/sqgicheck.md) |

The demos cover GLib, Gio, GTK 4, GStreamer, libsoup, GdkPixbuf, Cairo,
packaging, native executable entrypoints, native GI extension projects, and typed
kernels.

---

## Under the hood

The runtime is intentionally understandable. Core pieces are split across a
small set of C modules:

```text
src/
  main.c             CLI entry point and REPL
  sqgi_vm.c          VM setup and standard library wiring
  sqgi_import.c      import("Module") for typelibs and .nut files
  sqgi_gi.c          GIRepository function dispatch
  sqgi_gi_object.c   object wrappers, properties, async wrappers
  sqgi_marshal.c     GIArgument / GValue / GVariant conversion
  sqgi_signal.c      GObject signals with cross-thread dispatch
  sqgi_async.c       Task runtime and async/await support
  sqgi_subclass.c    GType registration and vfunc overrides
  sqgi_cairo.c       Cairo Context / Surface / Pattern bridge
  sqgi_json.c        dependency-free JSON codec
```

GObject Introspection metadata and libffi closures provide broad access to native
libraries without a generated binding layer for each API.

The bytecode JIT accelerates eligible Squirrel code. A separate compiler handles typed kernels. The
interpreter handles the remaining dynamic Squirrel code.

---

## Development

Run the main runtime/script test suite:

```sh
./test/run_tests.sh
```

Run CTest:

```sh
ctest --test-dir build --output-on-failure
```

AddressSanitizer build:

```sh
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DSQGI_ENABLE_ASAN=ON
cmake --build build-asan -j"$(nproc)"
```

Packaging tests:

```sh
bash tools/sqgipkg_tests/run_tests.sh build/sqgi
```

Static-analysis tests:

```sh
ctest --test-dir build -R sqgicheck --output-on-failure
```

---

## Project status

SQGI is a **working technology preview**.

It already has broad test coverage across marshalling, async, signals, GObject
properties, subclassing, `GVariant` / `GValue`, JSON, Cairo, packaging, static
analysis, and real native-library demos.

The project is still young. Unusual GI metadata shapes, platform-specific native
libraries, and the deprecated LLVM paths may expose bugs.

Small reproducible bug reports, focused test cases, benchmark contributions, and
real-world examples are welcome.

---

## License

SQGI is released under the [MIT License](LICENSE).

The Squirrel sources under `Squirrel3/` retain their upstream copyright.
