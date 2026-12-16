# SQGI release notes

These notes follow the repository's [Git tags](https://github.com/supercamel/sqgi/tags).
`sqgi --version` prints the numeric project version. A development build can
have a version number without a corresponding tag. Use a published tag or a
commit when pinning a [runtime source recipe](../packaging/desktop.md#runtime-selection).

| Version | Main changes |
| --- | --- |
| 0.3.24 (development) | [Android source builds](../packaging/android.md#selecting-sqgi-sources) support handwritten ARM64 and x86-64 JIT and kernel compilers. Android packaging defaults to `noble-android-r11` and warns when you select LLVM. |
| [v0.3.23-alpha](https://github.com/supercamel/sqgi/tree/v0.3.23-alpha) | [Launch sibling scripts](../api/README.md#launch-a-sibling-script) with `system.paths.script_dir` and `system.paths.executable`. Desktop packaging preserves the selected runtime when modules depend on another SQGI build. |
| 0.3.22 (development) | [Postcard asset guide](../packaging/assets.md). Android preview now reads assets from the staged app. |
| [v0.3.21-alpha](v0.3.21-alpha.md) | Changes since 0.3.2, including handwritten JIT defaults, ARM64 kernels, installed Squirrel modules, and updated sqgipkg3 guides. |
| [v0.3.2-alpha](v0.3.2-alpha.md) | Captured locals in callbacks returning from LLVM-compiled code. |
| [v0.3.1-alpha](v0.3.1-alpha.md) | Kernel object cache, JIT fixes, error messages and v3 asset staging. |
| [v0.3.0-alpha](v0.3.0-alpha.md) | General LLVM JIT, typed kernel imports and async execution, sqgipkg3. |
| [v0.2.4-alpha](v0.2-updates.md#v024-alpha) | Standard library additions and checker support. |
| [v0.2.3-alpha](v0.2-updates.md#v023-alpha) | Compiler fixes and portable bytecode packaging. |
| [v0.2.2-alpha](v0.2-updates.md#v022-alpha) | Android packaging, runtime and cross builds. |
| [v0.2.1-alpha](v0.2-updates.md#v021-alpha) | Windows packaging, module loading and GI table inputs. |
| [v0.2.0-alpha](v0.2.0-alpha.md) | Windows LLVM execution and manifest authoring. |
| [v0.1.7-alpha](v0.1.7-alpha.md) | LLVM JIT and typed kernel builds enabled by default. |

Older notes describe the defaults at the time. For current instructions see
[building SQGI](../index.md#build-from-source-on-linux),
[compiler selection](../kernels/README.md#build-and-run) and
[packaging with sqgipkg3](../packaging/README.md).

## Earlier 0.1 tags

| Tag | Main change |
| --- | --- |
| [v0.1.6-alpha](https://github.com/supercamel/sqgi/tree/v0.1.6-alpha) | Support for Meson's `pkgconfig` cross-file key. |
| [v0.1.5-alpha](https://github.com/supercamel/sqgi/tree/v0.1.5-alpha) | Removed a packaging dependency on the GLib chmod binding. |
| [v0.1.4-alpha](https://github.com/supercamel/sqgi/tree/v0.1.4-alpha) | Same source tree as v0.1.3-alpha. |
| [v0.1.3-alpha](https://github.com/supercamel/sqgi/tree/v0.1.3-alpha) | GI development package selection based on availability. |
| [v0.1.2-alpha](https://github.com/supercamel/sqgi/tree/v0.1.2-alpha) | Windows build packages in sqgipkg. |
| [v0.1.1-alpha](https://github.com/supercamel/sqgi/tree/v0.1.1-alpha) | Vala setup and bundled Windows font handling. |
| [v0.1.0-alpha.1](https://github.com/supercamel/sqgi/tree/v0.1.0-alpha.1) | Early Squirrel and GI runtime with Ubuntu suite selection for packaging sysroots. |
