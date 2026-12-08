# sqgipkg version 2 demos

The demo manifests use `schema_version: 2`. C and Vala libraries use shared
Meson recipes; the runtime recipe builds SQGI from this checkout. The Rust
example demonstrates the custom-build escape hatch. The standalone C entry
builds an executable without bundling SQGI. ImageViewer packages an existing
runtime and demonstrates a minimal GTK manifest.

Check Android preferences conflicts, default/external signing selection, and
creation/reuse of a private debug key without downloading dependencies:

```sh
python3 tools/sqgipkg_tests/test_android_signing.py build/sqgi -v
```

The real key-creation case uses an installed JDK's `keytool` when available.

From the repository root:

```sh
build/sqgi tools/sqgipkg explain \
  --manifest tools/sqgipkg_tests/native_vala_project/sqgipkg.json
build/sqgi tools/sqgipkg build \
  --manifest tools/sqgipkg_tests/native_vala_project/sqgipkg.json \
  --no-linux-deb-download --output /tmp/sqgipkg-vala --smoke-test ""
```

`--no-linux-deb-download` tests against installed host development libraries.
Omit it to use the declared private dependency sysroot. The demo runtime's
`HEAD` plus local `source` intentionally exercises this checkout; release
applications should select a pinned runtime revision.

Verify bytecode-only payloads for AppImage, Windows directory/NSIS, and Android
APK/AAB staging, including imports, file rules, renamed scripts and resources:

```sh
python3 tools/sqgipkg_tests/test_bytecode_packaging.py build/sqgi -v
```

The tests inspect binary headers and execute relocated payloads with the original
sources hidden. `compile_scripts: false` and `--no-compile-scripts` are rejected.

Run all packaging regressions and retain the generated AppImages and logs:

```sh
SQGIPKG_KEEP_TEST_WORK=1 CMAKE_BUILD_PARALLEL_LEVEL=4 \
  bash tools/sqgipkg_tests/run_tests.sh build/sqgi
```

The test prints its temporary output directory. It packages the actual demo
manifests, including the GTK/GStreamer overlay, and checks their outputs.

Run the focused kernel packaging tests without downloading dependencies or
building AppImages:

```sh
python3 tools/sqgipkg_tests/test_kernel_packaging.py build/sqgi -v
# Or, after configuring CMake with kernels enabled:
ctest --test-dir build -R '^sqgi_test_kernel_packaging$' --output-on-failure
```

Test compact dependency progress, polling guidance, retained logs, verbose mode,
and failure reporting without downloading packages:

```sh
python3 tools/sqgipkg_tests/test_progress.py build/sqgi -v
```

Test connection reuse, bounded parallel downloads, checksum/truncation failures,
and shared architecture-independent caches against a local HTTP server:

```sh
python3 tools/sqgipkg_tests/test_downloads.py build/sqgi -v
```

Check prebuilt Linux runtime selection, source-mode compatibility, supported
library layouts and architecture validation without accessing the network:

```sh
python3 tools/sqgipkg_tests/test_linux_runtime.py build/sqgi -v
```

These require a kernel-enabled runtime and execute compiled
Squirrel payloads. Linux hosts test both directory layouts; Windows hosts test
the Windows layout without requiring a POSIX shell. Coverage includes
explicit mappings for computed/aliased kernel paths, dynamic `script_dirs`,
shared kernel deduplication, missing transitive sources, relocation, and missing
packaged kernels. On Linux they also execute a generated AppRun using the host
runtime; they do not test bundling the runtime's shared-library dependencies.
The native Windows acceptance test packages and runs a kernel with the developer
PATH removed, then verifies failure when that kernel is removed from the package.

## Validation on 2026-09-15

| Demo | Linux AppImage smoke test | Windows directory under Wine |
| --- | --- | --- |
| NativeGI | Greeting and sum = 42 | Passed |
| NativeVala | Async results, progress and expected error | Passed |
| NativeRust | Counter = 42 and two signals | Not exercised |
| NativeEntryProject | Native entry and argument forwarding | Passed |
| GtkWidgetThemes | Bundled theme and clean GTK exit | Not exercised |
| GtkGstOverlay | Video pipeline and timed exit | Not exercised |
| ImageViewer (`demo/gtk4`) | Packaged image resource loaded | Not exercised |

The full packaging suite and 14 focused ergonomics regressions passed. Windows
packages were cross-built with an existing MinGW64 sysroot and executed under
Wine; these are not actual Windows or ARM64 acceptance results. The overlay
used its GTK fallback renderer because `gtk4paintablesink` was unavailable.

The demo runs exposed and fixed executable-only recipe validation, unnecessary
runtime test-target builds, and a MinGW `_inline` macro collision in the JIT
write log. The write-log unit test passed. The broader JIT member-plan test
failed identically in an unchanged HEAD checkout. A subsequent runtime fix
addresses its release-order correctness failures using conservative native
entry guards; native-coverage limitations remain. See the
[JIT investigation and validation](../../devdocs/docs/jit-member-plan-investigation-2026-09-15.md).
