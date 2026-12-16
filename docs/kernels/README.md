# Typed kernels

`sqgi.kernel` compiles a small, explicitly typed Squirrel-aligned language into
native code for numerical work and byte-oriented parsing. Run an entire loop
over typed arrays or the bytes of a Squirrel string in one call. Compilation
runs inside the application and reports syntax or type errors before the
module can be used.

## Build and run

The default desktop build enables typed kernels and the bytecode JIT.
On x86-64 and Linux ARM64, both compilers use handwritten backends.
Install the standard [build dependencies](../index.md#build-from-source-on-linux).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
build/sqgi demo/kernels/geometry.nut
```

**LLVM is deprecated** for both the JIT and the kernel compiler. CI covers
the handwritten backends. CMake preserves cached settings, so pass both flags
to migrate an existing build directory on x86-64 or Linux ARM64.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DSQGI_BYTECODE_JIT_BACKEND=AUTO -DSQGI_KERNEL_BACKEND=NATIVE
cmake --build build -j4
ctest --test-dir build -L '^kernel$' --output-on-failure
```

For interpreted bytecode, add `-DSQ_ENABLE_JIT=OFF`. The native kernel backend
inlines small helpers and uses direct native calls for larger method trees.
It has [smaller compilation limits](typed-modules.md) and generates code in
memory. The on-disk `.sqko` object cache is specific to LLVM.
`sqgi.kernel.backend` reports `"llvm"` or `"native"`. Check
`sqgi.kernel.available` to see whether kernels can run on the host.
If SQGI was built with `SQGI_ENABLE_KERNELS=OFF`, the `sqgi.kernel` table is absent.
The prebuilt Android runtime has kernels disabled. For an
[Android source build](../packaging/android.md#selecting-sqgi-sources),
set `targets.android.compiler` to `"native"` for handwritten ARM64 or x86-64
kernels. Set `runtime.jit` to `false` to interpret bytecode alongside them.

### Legacy LLVM builds

On desktop architectures without a handwritten backend, CMake retains the
LLVM fallback. The legacy options `-DSQGI_KERNEL_BACKEND=LLVM` and
`-DSQGI_BYTECODE_JIT_BACKEND=LLVM` require LLVM 18 development headers and
a matching library. For a custom installation, set `LLVM_ROOT` or specify
`SQGI_LLVM_INCLUDE_DIR` and `SQGI_LLVM_LIBRARY`. To build an interpreter
without either compiler, use `-DSQ_ENABLE_JIT=OFF -DSQGI_ENABLE_KERNELS=OFF`.

When distributing an LLVM-enabled application, include the LLVM runtime library
and its dependencies. End users do not need compiler tools or development headers.

### LLVM kernel object cache

The LLVM backend can reuse compiled objects across runs. Set
`SQGI_KERNEL_CACHE=0` to disable this disk cache for a process.
`SQGI_KERNEL_CACHE_DIR` selects an explicit cache directory. Otherwise SQGI
uses `$XDG_CACHE_HOME/sqgi/kernels` when available, then falls back to
`~/.cache/sqgi/kernels` on Linux or `%LOCALAPPDATA%\sqgi\kernels` on
Windows. Setting `SQGI_KERNEL_DUMP_IR` or `SQGI_KERNEL_NOINLINE` bypasses the
disk cache. The per-VM cache of imported modules is separate.

## Example

```squirrel
// transform.sqk
const MAX_POINTS = 8

struct Point {
    x: f64
    y: f64

    function scale_by(factor: f64) {
        this.x *= factor
        this.y *= factor
    }
}

export function transform(input: Point[MAX_POINTS], inout output: Point[MAX_POINTS],
                          count: i64, scale: f64) {
    require(count >= 0 && count <= MAX_POINTS)
    for (local i = 0; i < count; i++) {
        output[i].x = input[i].x
        output[i].y = input[i].y
        output[i].scale_by(scale)
    }
}
```

```squirrel
local m = import("transform.sqk");
local input = m.array("Point", 8);
local output = m.array("Point", 8);
input.set(0, { x = 3.0, y = 4.0 });
m.transform(input, output, 1, 2.0);
print(output.get(0).x + "\n"); // 6
```

`import("path.sqk")` compiles the kernel module once per VM, caches its export
table, and resolves relative paths against the calling script (falling back to
the working directory and `SQGI_APP_SHARE` in packaged apps). Multiple scripts
that `import` the same `.sqk` file share the same compiled module and can pass
each other's typed buffers and class instances.

For in-memory source, use `sqgi.kernel.compile(source, optional_filename)`.
`sqgi.kernel.load(path)` is also available for uncached CWD-relative loading.
`sqgipkg3` automatically bundles literal `import("path.sqk")` and
`sqgi.kernel.load("path.sqk")` references (along with transitive `.sqk`
`import "..."` dependencies). For computed paths use a schema v3
[asset rule](../packaging/sqgipkg3.md#scripts-and-assets) and check the
resulting path inside the package. Only `export` functions become module
functions. Class names become constructors. Helper functions must be defined
before callers. Closures and
typed buffers retain the compiled module independently of the module table's
lifetime.

The [geometry example](https://github.com/supercamel/sqgi/blob/master/demo/kernels/geometry.sqk) also demonstrates
helper functions and reduction over struct fields.

## Parsing Squirrel strings

Declare a read-only `u8[]` parameter and pass a Squirrel string directly.
This example finds the first colon and returns its byte offset, or `-1` if
the string has no colon.

```squirrel
local parser = sqgi.kernel.compile(@"
    export function separator(text: u8[]): i64 {
        for (local i = 0; i < text.len(); i++) {
            if (text[i] == 58) { return i }
        }
        return -1
    }
")
assert(parser.separator("key:value") == 3)
assert(parser.separator("") == -1)
```

- `text.len()` counts bytes, including embedded zeroes. UTF-8 characters can
  occupy several bytes. Each indexed read produces an `i64` in `0..255`.
  The usual bounds checks apply and the terminating zero is outside the buffer.
- `u8[]` accepts any string length, including zero. Use `u8[N]` to require
  exactly `N` bytes. Helpers and methods accept both forms. The optional
  `in` modifier makes read-only access explicit.
- Synchronous calls borrow the string without copying. Each async byte
  argument is copied once into worker-owned storage before dispatch. The
  worker can finish even if the caller releases its string.
- Only Squirrel strings supply byte buffers. Kernels cannot write to them,
  declare `inout` byte parameters or use `u8` for scalar values, return types,
  fields or local storage. Use an `i64[]` output array for parsed numbers.

Run `build/sqgi demo/kernels/parse_ipv4.nut` for a
[complete IPv4 parser](https://github.com/supercamel/sqgi/blob/master/demo/kernels/parse_ipv4.sqk).

## Splitting modules with `import`

Kernel modules loaded from files can split shared types, constants, and helpers
across multiple `.sqk` files with top-level `import`:

```squirrel
import "math.sqk"
import "subsystems/motor.sqk"
```

- Paths are resolved relative to the importing `.sqk` file (with fallback to
  `SQGI_APP_SHARE` for relative paths in packaged apps).
- Imported files are canonicalized and included at most once (diamond imports
  are deduplicated automatically). Circular imports are rejected at compile time.
- Syntax and type errors report the originating `file:line`.
- `import` requires a file loader (`sqgi.kernel.load`, or `sqgi.kernel.compile`
  with an explicit filename).

## Language

Kernels support both the **Squirrel-style typed syntax** shown below and the
legacy C-style syntax (`export f64 f(in f64 a[4], i64 n) { f64 x = 0.0; ... }`)
for backward compatibility.

- **Scalars**: `i64`, `f64`, `bool`; functions may return a scalar or `void`
  (omitting `: Type` on `function` means `void`).
- **Constants**: module-level and block-local `const NAME = <const-expr>` or
  `const NAME: Type = <const-expr>` (`i64`, `f64`, `bool`). Compile-time
  constant expressions support arithmetic, comparisons, boolean ops,
  parentheses, and references to earlier constants. `i64` constants can also be
  used as fixed array extents (`a: f64[N]`, `local buf: i64[N]`).
- **Structs**: `struct Name { field: type ... }` with `i64`/`f64` fields, stored
  in typed arrays. Structs support both mutating methods (`function step(...)`)
  and read-only methods (`in function norm(): f64`), callable on array elements
  (`arr[i].step(...)`) and on `StructName` / `inout StructName` helper
  parameters. Aggregate values and whole-struct assignment are unsupported.
- **Classes**: `class Name { field: type ... }` with fixed `i64`/`f64`/`bool`
  fields, persistent reference identity, and typed methods (mutating or `in`).
  See [typed modules](typed-modules.md).
- **Parameters**: scalars by value (`dt: f64`); fixed arrays (`a: T[N]`),
  runtime-sized arrays (`a: T[]`), struct references (`s: StructName`, in
  helpers), and class references (`c: ClassName`). Borrowed parameters default
  to read-only (`in`); prefix with `inout` for mutable access (explicit `in` is
  also accepted). Arrays expose `a.len()`. [Byte buffers](#parsing-squirrel-strings)
  are always read-only.
- **Locals**: `local x = expr` (type inferred from initializer) or
  `local x: Type = expr`; zero-initialized local classes (`local c: Counter`)
  and fixed-size scalar/struct arrays (`local buf: f64[16]`); nested lexical
  blocks, assignment, `+=`/`-=`/`*=`/`%=`, and `++`/`--` on `i64`.
- **Expressions**: `+`, `-`, `*`, `/`, integer `%`, unary minus, comparisons,
  `!`, and short-circuit `&&`/`||`.
- **Control flow**: braced `if` / `else if` / `else`, `for`, `while`, `require`,
  and `return`. Semicolons are optional at line endings.
- **Calls**: direct helper and method calls with scalars, arrays, struct
  elements, and class references, including void calls and early returns. Calls
  retain borrow/aliasing checks; helpers and methods must be declared before use
  and recursion is rejected.
- **Comments and literals**: `//` line comments, `/* ... */` block comments,
  decimal integer/float literals and exponents.

All types are checked statically and operands must match. Literals are not
contextually typed: `1` is `i64` and `1.0` is `f64`. For-loop steps must be
straight-line assignments or `++`/`--`. Scalar locals require initialization and
non-void functions must return on every path recognized by the checker.

Integer add/subtract/multiply/negation wrap in 64 bits. Integer division truncates
toward zero and rejects division by zero and `INT64_MIN / -1`. Integer remainder
`%` follows truncating division: a nonzero result has the dividend's sign
(`-7 % 3 == -1`, `7 % -3 == 1`). Zero divisors raise an arithmetic error;
`INT64_MIN % -1` is defined as zero. `%` has the same precedence as `*` and `/`,
and `%=` supports scalar, array-element and field assignments. Both require
`i64` operands. Floating code uses
scalar binary64 operations without reassociation or contraction. Entry establishes
nearest-even rounding, gradual underflow and masked hardware floating exceptions;
exit restores the caller's floating-point settings. NaNs, infinities and signed zero are supported.
Full-width signed values can enter through arguments; the minimum `i64` decimal
literal is not yet supported because unary minus follows positive-literal range
checking.

Not implemented: other scalar widths, casts, bitwise operators,
nested structs, struct values, runtime-sized local/multidimensional
arrays, `break`, `continue`, forward calls, tables, inheritance, managed string operations,
non-math intrinsics, pointers, managed heap allocation inside kernels,
callbacks, foreign calls, threads or GPU execution.
These produce compilation errors rather than interpreter fallback.

## Host buffers and errors

`module.array("i64"|"f64"|struct_name, count)` creates fixed-size, zero-initialized
storage (count may be zero). `len()` returns its runtime length. `get(index)` returns a scalar or copied field table; `set(index, value)`
validates types and all struct fields before writing. Integer and floating host
values are distinct: pass `2.0` to an `f64` parameter. Buffers must originate from
the same compiled module and match the declared type. Fixed array parameters
require an exact extent; runtime-sized parameters accept any allocated length.

Module arrays pass by reference. Per-element `set`/`get` conversion is
explicit and can be expensive: retain typed arrays between calls. There are no
views, bulk transfers or foreign-buffer adapters yet.

Multiple read-only arguments may share a buffer. Any overlap involving `inout`
is rejected before execution. There are no buffer views, so buffer
identity proves overlap. Owners remain rooted for the whole synchronous call,
and generated code cannot reenter the VM, resize or release their storage.

Native indexing checks reject negative or excessive indices before address
calculation. Requirements, integer division and loop budgets also return errors
through the call boundary, including the source filename/line. Writes preceding
an execution error remain visible. There is no rollback or interpreter replay.
A failed boundary validation performs no kernel writes.

Modules allow up to 1 MiB of source (across all imported files), 256 functions,
32 parameters per function, 64 fields per struct and nesting depth 64. With
LLVM, call-local storage is limited to 64 KiB per function and 256 KiB along a
call chain, with call depth at most 32. These are source-storage limits, not
total machine-stack limits. The NATIVE backend has smaller storage and code-size
limits. Exceeding a compiler limit raises a compilation error; there is no
interpreter fallback.

Host arrays contain at most 1,048,576 elements and occupy at most 64 MiB.

Each synchronous Squirrel call has a fixed budget of 1,000,000 loop-condition
evaluations, including the final false condition, so accidental infinite loops
cannot freeze the main thread. For long-running or parallel work, use the
`_async` variants below. These checks do not make generated code a security sandbox.

## Async threaded kernels

Exported kernel functions and typed class methods are **synchronous by default**
(so sync kernels pay no cancellation-check overhead). Mark a function or class
method with the `async` keyword (`export async function fn(...)` or
`async function method(...)` / `in async function method(...)`) to execute it on
a GLib worker thread pool and return a standard `sqgi.Task`:

```squirrel
// drone_sim.sqk
export async function plane_step_n(inout body: Body, cfg: Config, env: Env,
                                   dt: f64, steps: i64): f64 { ... }
```

```squirrel
local sim = import("drone_sim.sqk")

async function run_parallel() {
    // Fan out across CPU cores; read-only buffers (cfg, env) can be shared safely
    local tasks = [
        sim.plane_step_n(body1, cfg, env, 0.001, 50000),
        sim.plane_step_n(body2, cfg, env, 0.001, 50000),
    ]
    await sqgi.all(tasks)
}
```

- **Cooperative cancellation**: Async kernels have no 1,000,000-tick cap and
  instead check a cooperative cancellation flag on every loop tick. Calling
  `task.cancel("reason")` signals the running worker thread to exit promptly
  and rejects the `Task` with `{ __cancelled = true, reason = "reason" }`.
- **Runtime borrow locks**: While an async kernel is in flight, `in` buffers are
  read-locked (concurrent reads and other `in` calls are allowed; writes are
  rejected) and `inout` buffers are write-locked (all main-thread reads, writes,
  and conflicting calls are rejected until the worker completes).
- **Safe lifetimes**: Worker threads retain their own references to the compiled
  module and buffer storage, so main-thread errors or VM teardown never race
  with in-flight workers.

See [the async parallel demo](https://github.com/supercamel/sqgi/blob/master/demo/kernels/async_parallel.nut) for a complete example of parallel worker fan-out and cancellation.

## Using kernels efficiently

Load or compile a module once, retain its functions, and reuse its typed buffers.
Repeated `load` calls recompile the source (`import("*.sqk")` caches per VM).
For small calculations, compilation and per-element `set`/`get` conversion can
cost more than execution saves. Batch work inside a kernel instead of calling it
once per element from Squirrel, and use `*_async` for long-running work so the
application's main loop stays responsive.

## Standard math functions and constants

Math functions and constants matching Squirrel's standard math library are built
into kernel expressions: no import or Squirrel callback is needed.

### Built-in math constants (`f64`)

`PI`, `E`, `TAU`, `HALF_PI`, `SQRT2`, `LN2`, `LN10` (shadowable by local variables).

### Built-in math functions

Most functions take `f64` operands (write `sqrt(4.0)`, not `sqrt(4)`). The
Squirrel stdlib helpers `abs`, `min`, `max`, `clamp`, `sign`, and `wrap` accept
either `f64` or `i64` (operands must match). Predicates return `bool`. Helpers
declared earlier in the module can shadow these names. Recursive helper calls
remain unsupported.

| Family | Functions |
|---|---|
| Roots and powers | `sqrt`, `cbrt`, `hypot`, `pow` |
| Trigonometry and angles | `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `deg2rad`, `rad2deg` |
| Hyperbolic | `sinh`, `cosh`, `tanh`, `asinh`, `acosh`, `atanh` |
| Exponential and logarithmic | `exp`, `exp2`, `expm1`, `log`, `log2`, `log10`, `log1p` |
| Magnitude, sign and rounding | `fabs`, `abs` (`f64`/`i64`), `sign` (`f64`/`i64`), `floor`, `ceil`, `trunc`, `round` |
| Range, interpolation and selection | `min` (`f64`/`i64`), `max` (`f64`/`i64`), `clamp` (`f64`/`i64`), `lerp` (`f64`), `fmin`, `fmax`, `copysign` |
| Remainder and wrapping | `fmod`, `remainder`, `wrap` (`f64`/`i64`, requires `period > 0`) |
| Error and gamma | `erf`, `erfc`, `tgamma`, `lgamma` |
| Classification (`bool` result) | `isnan`, `isinf`, `isfinite`, `signbit` |

`clamp(x, lo, hi)` and `lerp(a, b, t)` take three arguments; `atan2(y, x)`,
`pow(x, y)`, `hypot(x, y)`, `fmod(x, y)`, `remainder(x, y)`, `min(a, b)`,
`max(a, b)`, `fmin(x, y)`, `fmax(x, y)`, `copysign(x, y)`, and `wrap(x, period)`
take two arguments; the rest take one. `wrap(x, period)` checks `period > 0`
with `require` semantics and wraps into `[0, period)`. `round` rounds halfway
cases away from zero. `fmod` uses a quotient truncated toward zero; `remainder`
uses the nearest integer quotient, ties to even. Integer `%` remains a separate
`i64` operation. Floating results follow binary64/libm behavior: domain errors
and poles produce NaN/infinity rather than a kernel exception. Use
`require(isfinite(value))` when invalid/nonfinite results should stop work.
Math accuracy follows the platform library; bitwise portability across different
platforms is not promised. `errno` is not part of the kernel interface.

```squirrel
export function wave(phase: f64, amplitude: f64): f64 {
    require(isfinite(phase) && isfinite(amplitude))
    return sin(phase) * amplitude
}
```

See [the math demo](https://github.com/supercamel/sqgi/blob/master/demo/kernels/math.nut) for a complete example.
