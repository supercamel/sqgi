# SQGI API Reference

This is a flat reference for every runtime function and helper SQGI exposes on top of vanilla Squirrel. For tutorial-style introductions, see the [language tutorial](../language/00-chapter-map.md).

Conventions in this document:

- **Signature** shows argument names; defaults are shown after `=`.
- **Returns** describes the value placed on the stack on success.
- **Throws** lists exception conditions. Anything not listed propagates from inner calls.
- **Calling context**: most functions must run on the main thread that owns the VM. Cross-thread calls into Squirrel are not supported and will crash.
- "Task" means an awaitable object created by `sqgi.Task` or one of the wrappers; see [Tasks](#sqgitask).

## Contents

- [Top-level builtins](#top-level-builtins)
  - [`import`](#import)
  - [`import("system")`](#importsystem)
- [Async runtime: `sqgi.*`](#async-runtime-sqgi)
  - [`sqgi.Task`](#sqgitask)
  - [Task methods](#task-methods)
  - [`sqgi.sleep`](#sqgisleep)
  - [`sqgi.timeout_add`](#sqgitimeout_add)
  - [`sqgi.source_remove`](#sqgisource_remove)
  - [`sqgi.all`](#sqgiall)
  - [`sqgi.race`](#sqgirace)
  - [`sqgi.gio_async`](#sqgigio_async)
  - [`sqgi.socket_add_watch`](#sqgisocket_add_watch)
  - [`sqgi.bytes_to_array`](#sqgibytes_to_array)
  - [`sqgi.bytes_from_array`](#sqgibytes_from_array)
- [GObject helpers: `sqgi.*`](#gobject-helpers-sqgi)
  - [`sqgi.new_object`](#sqginew_object)
  - [`sqgi.register_class`](#sqgiregister_class)
  - [`sqgi.chain_up`](#sqgichain_up)
  - [`sqgi.GError`](#sqgigerror)
- [JSON: `sqgi.json.*`](#json-sqgijson)
  - [`sqgi.json.parse`](#sqgijsonparse)
  - [`sqgi.json.stringify`](#sqgijsonstringify)
  - [`_tojson` metamethod](#_tojson-metamethod)
- [Language extensions](#language-extensions)
  - [`async` functions](#async-functions)
  - [`await` expression](#await-expression)
  - [Cancellation marker](#cancellation-marker)
- [Standard library extensions](#standard-library-extensions)
  - [Math globals](#math-globals)
  - [String methods and globals](#string-methods-and-globals)
  - [Array methods](#array-methods)
  - [Table methods](#table-methods)
  - [Base globals](#base-globals)
- [Auto-async GIO wrappers](#auto-async-gio-wrappers)
- [Native Cairo wrappers](cairo.md)

---

## Top-level builtins

### `import`

```squirrel
import(name)
import(name, version)
import("path/to/script.nut")
import("path/to/module.sqk")
import("system")
```

Load a GObject Introspection namespace, execute a Squirrel script, or compile
a [typed kernel module](../kernels/README.md).
For relative `.nut` imports SQGI checks the working directory, the importing
script's directory and the packaged app root. If a bare name like
`import("squeeze.nut")` still has no match, SQGI looks for
`squeeze/squeeze.nut` under `import("system").paths.modules`. This is
`share/sqgi` in the installation or `SQGI_APP_SHARE` for a packaged application.
Use explicit paths for local files and run apps from trusted working directories.
See [bundling installed modules](../packaging/sqgipkg3.md#installed-squirrel-modules).
`import("system")` loads SQGI's built-in read-mostly system information module.

**Arguments**

- `name` (string): GI namespace name (`"Gio"`, `"GLib"`, `"Gtk"`, ...),
  the built-in `"system"` module, or a path ending in `.nut` or `.sqk`.
- `version` (string, optional): GI typelib version (`"2.0"`, `"4.0"`). Omit it for a script or kernel path.

**Returns**

- For GI imports: a **namespace table** whose slots are the public symbols (functions, classes, enums, constants) of the library.
- For `.nut` imports: the value returned by the script (executed in the root table).
- A `.sqk` import returns the cached kernel exports for this VM.
- For `import("system")`: a table with OS, CPU, runtime, path, package, and
  environment helpers.

**Throws**

- `"import: expected a string argument"` if `name` is missing or not a string.
- GI errors if the typelib can't be loaded or the version doesn't match.

**Examples**

```squirrel
local Gio  = import("Gio")
local Gtk  = import("Gtk", "4.0")
local help = import("test/helper.nut")
local system = import("system")
```

### `import("system")`

```squirrel
local system = import("system")
```

Returns a fresh table describing the current process environment, plus portable
OS helpers. Use GLib/Gio for other filesystem and process operations.

Shape:

```squirrel
system.os = {
    name = "linux",          // "linux", "android", "windows", "macos", "bsd", ...
    family = "unix",         // "unix", "windows", or "unknown"
    pretty_name = "...",     // human-readable OS name when available
    version = "...",         // OS version string or null
    id = "..."               // OS id from GLib, or null
}

system.cpu = {
    arch = "x86_64",         // normalized target architecture
    endian = "little"        // "little", "big", or "unknown"
}

system.runtime = {
    sqgi_version = "0.3.21", // example build
    squirrel_version = "Squirrel 3.2 stable",
    squirrel_version_number = 320,
    jit = true,
    kernels = true,
    debug = false
}

system.android = null        // non-Android builds
// Android builds instead expose:
// { abi = "arm64-v8a", api_level = 34, min_api_level = 31 }

system.paths = {
    home = "...",
    tmp = "...",
    config = "...",
    cache = "...",
    data = "...",
    current = "...",
    script_dir = "...",      // active script's absolute directory, or null
    executable = "...",      // absolute SQGI CLI path, or null
    modules = "...",         // installed module root or SQGI_APP_SHARE
    app_share = null,        // SQGI_APP_SHARE when packaged
    app_resources = null     // SQGI_APP_RESOURCES when packaged
}

system.package = {
    packaged = false,
    app_share = null,
    resources = null
}
```

Environment helpers:

```squirrel
system.env.get(name)  // string or null
system.env.has(name)  // bool
system.env.all()      // table of current environment variables
```

`system.env.get` and `system.env.has` read the live process environment, so they
reflect changes made through GLib such as `GLib.setenv` and `GLib.unsetenv`.
The snapshot tables such as `paths` and `package` are rebuilt each time
`import("system")` is called.

#### Launch a sibling script

Since SQGI 0.3.23, a library can capture its own directory and the running
interpreter while loading. A packaged module's `__FILE__` and stack traces
can contain relative debug names. Use the runtime paths for file access.

```squirrel
local GLib = import("GLib")
local Gio = import("Gio")
local paths = import("system").paths
if (paths.script_dir == null) throw "Load this module with import()"
local worker = GLib.build_filenamev([paths.script_dir, "worker.nut"])

return function() {
    if (paths.executable == null) throw "No SQGI script runner available"
    return Gio.Subprocess.new([paths.executable, worker], Gio.SubprocessFlags.stdout_pipe)
}
```

`script_dir` reflects the innermost active file on this VM thread. SQGI
records it at entry to a CLI script, `import()` of a script, or the embedding
API's `sqgi_vm_dofile()`. On return or error, the previous directory is
restored. With no active file, including at the top level of `-e` or the
REPL, the value is `null`. Squirrel's own `dofile()`, `loadfile()` and
`compilestring()` do not establish an SQGI import frame. **Capture the path
at module scope.** A later callback may see its caller's directory or `null`.

`executable` identifies the running Linux or Windows SQGI CLI, including
the interpreter inside a bundle. Coroutines share this value. It is `null`
in embedded hosts, on unsupported platforms and when discovery fails.
Passing both paths as separate arguments leaves the working directory intact
for user files. See [packaging workers](../packaging/sqgipkg3.md#packaging-workers).

#### Platform details

On Android, `os.name` and `os.id` are `"android"`, `os.family` is `"unix"`,
and the OS version comes from Android's release property. `android.api_level`
is the running device's API level (or null when unavailable), while
`android.min_api_level` is the minimum API used to compile this SQGI runtime.
`android.abi` and `cpu.arch` describe the running binary, including under native
translation: an ARM64 binary reports `"arm64-v8a"` and `"aarch64"` on an x86-64
emulator. The default Android runtime uses the interpreter. See
[Android source builds](../packaging/android.md#selecting-sqgi-sources)
for experimental compiler support.

Examples:

```squirrel
local system = import("system")

print(system.os.name + " " + system.cpu.arch + "\n")

local home = system.env.get("HOME")
if (home != null) print("home: " + home + "\n")

if (system.package.packaged) {
    print("resources: " + system.paths.app_resources + "\n")
}
```

---

## Async runtime: `sqgi.*`

### `sqgi.Task`

```squirrel
sqgi.Task()
```

Create a new pending Task. The Task is a Squirrel table tagged with `__sqgi_task` and carrying the methods listed below.

**Returns**

A new pending Task.

**Notes**

A Task transitions exactly once: from pending → resolved or pending → rejected. Subsequent `resolve` / `reject` calls are ignored. Use `then` / `catch` to attach handlers; they fire on the next main-loop tick after settlement.

### Task methods

Given `local t = sqgi.Task()`:

#### `t.resolve(value)`

Fulfill the task with `value`. Wakes all attached `then` handlers and any `await` waiters. No-op if already settled.

#### `t.reject(error)`

Reject the task with `error`. Wakes all attached `catch` handlers. If no `catch` handler ever runs, an "unhandled rejection" is logged on the next tick. No-op if already settled.

#### `t.then(on_fulfilled)`

Register a continuation that runs when the task resolves. Returns a **derived Task** that resolves with whatever `on_fulfilled(value)` returns (or rejects if it throws). Rejection propagates through `then` to the derived task.

#### `t.catch(on_rejected)`

Register a rejection handler. Returns a derived Task. If `on_rejected(error)` returns normally, the derived task **resolves** with that value (turning a rejection into a success). If it re-throws, the derived task rejects.

#### `t.cancel(reason = null)`

Request cancellation. Two effects:

1. If the task was created via `sqgi.gio_async` (directly or via the auto-async wrapper), the underlying `Gio.Cancellable` is cancelled, so C-side work stops as soon as it checks the cancellable.
2. The task is rejected with `{ __cancelled = true, reason = reason }`.

Idempotent: cancelling an already-settled task is a no-op.

### `sqgi.sleep`

```squirrel
sqgi.sleep(ms)
```

Schedule a Task that resolves after `ms` milliseconds.

**Arguments**

- `ms` (integer): delay in milliseconds.

**Returns**

A Task that resolves with the actual elapsed milliseconds (an integer; close to `ms`, but limited by main-loop scheduling).

**Throws**

- `"sleep: expected integer ms"` if `ms` is not an integer.

**Notes**

Requires a running main loop. Cancellable: `task.cancel()` removes the underlying GLib timeout.

### `sqgi.timeout_add`

```squirrel
sqgi.timeout_add(ms, fn)
```

Schedule a GLib timeout. Lower-level than `sqgi.sleep`; does not return a Task.

**Arguments**

- `ms` (integer): interval in milliseconds.
- `fn` (function): called with no arguments each tick. Return `true` to keep firing, `false` to stop.

**Returns**

An integer source id, suitable for `sqgi.source_remove`.

**Throws**

- `"timeout_add: expected integer ms"`
- `"timeout_add: expected function"`

### `sqgi.source_remove`

```squirrel
sqgi.source_remove(id)
```

Remove a GLib source previously added by `sqgi.timeout_add` (or any GIO call that returned a source id).

**Arguments**

- `id` (integer): the source id.

**Returns**

`true` if the source was removed, `false` if it was not found.

### `sqgi.all`

```squirrel
sqgi.all(tasks)
```

Wait for an array of Tasks (or plain values). Resolves when every Task has resolved; rejects on the first rejection.

**Arguments**

- `tasks` (array): each element is a Task or a plain value (passed through unchanged).

**Returns**

A Task that resolves with an array of results, in input order.

**Notes**

If any element is rejected, the aggregate Task rejects with that error; other Tasks keep running but their results are discarded. To isolate per-item failures, have each Task catch its own errors and return a result record (see [end-to-end patterns and recipes](../language/11-end-to-end-patterns-and-recipes.md)).

### `sqgi.race`

```squirrel
sqgi.race(tasks)
```

Settle as soon as any input Task settles.

**Arguments**

- `tasks` (array): Tasks or plain values.

**Returns**

A Task that resolves or rejects with the first settled input.

**Notes**

The losing Tasks are **not** cancelled automatically. If you need that, cancel them explicitly. Plain (non-Task) values in `tasks` cause immediate resolution with the first such value.

### `sqgi.gio_async`

```squirrel
sqgi.gio_async(initiator, finisher)
```

Wrap a GIO `_async` / `_finish` pair as an awaitable Task. Most users should rely on the [auto-async wrappers](#auto-async-gio-wrappers) instead; use this directly for custom pairings.

**Arguments**

- `initiator(cancellable, ready_cb)` (function): calls the `_async` method with the supplied cancellable and ready callback.
- `finisher(async_result)` (function): calls the `_finish` method and returns the value (or array of values).

**Returns**

A Task whose resolved value is whatever `finisher` returned. Cancellable via `task.cancel(reason)`: a fresh `Gio.Cancellable` is allocated and bound to the Task.

**Example**

```squirrel
local Gio = import("Gio")
local f = Gio.File.new_for_path("/etc/hostname")
local task = sqgi.gio_async(
    @(c, cb) f.load_contents_async(c, cb),
    @(res)   f.load_contents_finish(res)
)
local result = await task
```

### `sqgi.socket_add_watch`

```squirrel
sqgi.socket_add_watch(socket, condition, fn, cancellable = null)
```

Attach a callback to a `Gio.Socket` condition (readable, writable, hangup).

**Arguments**

- `socket` (`Gio.Socket`): the socket to watch.
- `condition` (`GLib.IOCondition` flags): conditions to watch for.
- `fn(socket, condition)` (function): receives the original socket and the flags that are ready. Check the flags with `&` when watching multiple conditions. Return `true` to keep watching or `false` to remove the watch.
- `cancellable` (`Gio.Cancellable`, optional): if cancelled, the watch is removed.

**Returns**

The integer source ID. Call `sqgi.source_remove(id)` to remove an active watch. Cancelling the `Gio.Cancellable` removes the watch on the next dispatch without invoking the callback.

### `sqgi.bytes_to_array`

```squirrel
sqgi.bytes_to_array(value)
```

Convert a Squirrel byte-string into an array of integers in `[0, 255]`. If `value` is already an array, it is returned as-is.

**Arguments**

- `value` (string or array).

**Returns**

An array of integers.

**Throws**

- `"bytes_to_array: missing argument"`
- `"bytes_to_array: expected string"` if `value` is not a string or array.

**Notes**

SQGI represents `GBytes` payloads as 8-bit-clean Squirrel strings for performance. Use this helper when you need numeric per-byte access.

### `sqgi.bytes_from_array`

```squirrel
sqgi.bytes_from_array(value)
```

Convert an array of integers (each in `[0, 255]`) into an 8-bit-clean Squirrel string. If `value` is already a string, it is returned as-is. Values outside `[0, 255]` are truncated to their low 8 bits.

**Throws**

- `"bytes_from_array: missing argument"`
- `"bytes_from_array: expected array"`
- `"bytes_from_array: non-integer element"`

---

## GObject helpers: `sqgi.*`

### `sqgi.new_object`

```squirrel
sqgi.new_object(klass, properties)
```

Construct a GObject instance with initial properties. Equivalent to `g_object_new_with_properties` in C.

**Arguments**

- `klass`: a GI-exposed class (e.g. `Gio.Application`) or a class returned by `sqgi.register_class`.
- `properties` (table): `"property-name" = value` pairs. Property names use hyphens, not underscores. Values are marshalled to `GValue` automatically.

**Returns**

A Squirrel instance wrapping the new GObject.

**Throws**

- `"new_object: expected class as first argument"`
- `"new_object: expected table as second argument"`
- `"new_object: class has no __gtype slot (not a GObject class?)"`
- `"new_object: unknown GType"`
- `"new_object: GType is not a GObject subtype"`
- `"new_object: unknown property"`
- `"new_object: failed to marshal property value"`
- `"new_object: g_object_new_with_properties returned NULL"`

### `sqgi.register_class`

```squirrel
sqgi.register_class({
    name      = "SqgiMyType",
    parent    = SomeGObjectClass,
    overrides = { vfunc_name = function(self, ...) { ... }, ... },
})
```

Register a new GObject subtype implemented in Squirrel.

**Arguments (table fields)**

- `name` (string): GType name. Must be unique within the process.
- `parent` (class): a GI-exposed GObject class to inherit from.
- `overrides` (table, optional): map of vfunc names to Squirrel functions. Each function receives `self` (the instance) followed by the vfunc's declared arguments.

**Returns**

A Squirrel class object that can be passed to `sqgi.new_object`.

**Threading**

vfunc overrides may only be invoked from the main thread (the thread owning the VM). vfuncs invoked from worker threads will crash.

**Example**

```squirrel
local Gio = import("Gio")
local MyApp = sqgi.register_class({
    name = "SqgiMyApp",
    parent = Gio.Application,
    overrides = {
        activate = function(self) { print("activated\n") },
        startup  = function(self) { sqgi.chain_up(); print("started\n") },
    },
})
local app = sqgi.new_object(MyApp, { "application-id" = "org.example.MyApp" })
app.run(vargv)
```

### `sqgi.chain_up`

```squirrel
sqgi.chain_up()
```

Inside a vfunc override, call the parent class's implementation of the same vfunc with the **same arguments** the override received. Has no return value (the parent's return is discarded by current bindings).

**Throws**

- `"chain_up: not inside a vfunc override"` if called from anywhere else.

**Notes**

Chain up when extending parent behavior (logging, additional setup) rather than replacing it. Forgetting to chain up in `startup`, `activate`, or `dispose` causes subtle initialization bugs.

### `sqgi.GError`

```squirrel
sqgi.GError(domain, code, message)
```

Construct a Squirrel instance representing a `GError`. SQGI also throws this class for failures in GIO/GLib calls.

**Fields**

- `domain` (string): error domain quark name, e.g. `"g-file-error"`.
- `code` (integer): error code within the domain.
- `message` (string): human-readable description.

**Metamethods**

- `_tostring`: returns `"<domain>:<code>: <message>"`.

**Usage**

```squirrel
try {
    f.load_contents(null)
} catch (e) {
    if (e instanceof sqgi.GError) {
        print(e.domain + " " + e.code + " " + e.message + "\n")
    }
}
```

---

## JSON: `sqgi.json.*`

### `sqgi.json.parse`

```squirrel
sqgi.json.parse(text)
```

Parse a JSON document into Squirrel values.

**Arguments**

- `text` (string): JSON-encoded data.

**Returns**

The decoded value:

| JSON | Squirrel |
|---|---|
| `null` | `null` |
| `true` / `false` | `true` / `false` |
| Number (integer literal, no `.` or `e`) | integer |
| Number (with `.` or exponent) | float |
| String | string |
| Array | array |
| Object | table |

**Throws**

- `"json.parse: expected a string"`
- `"json.parse: <reason> at line N, col M"` on syntax error.
- `"json.parse: trailing garbage at line N, col M"` if extra non-whitespace characters follow the value.
- `"json.parse: nesting too deep (cycle?)"` past 128 levels of nesting.

**Notes**

The parser is strict (no comments, trailing commas, or single-quoted strings). Surrogate pairs in `\uXXXX` escapes are decoded to UTF-8.

### `sqgi.json.stringify`

```squirrel
sqgi.json.stringify(value)
```

Serialize a Squirrel value to JSON.

**Arguments**

- `value`: any of `null`, bool, integer, float, string, array, table, or class instance with a `_tojson` metamethod.

**Returns**

A JSON-encoded string.

**Throws**

- `"json.stringify: missing value"`
- `"json.stringify: table key must be a string"` (tables with non-string keys cannot be represented in JSON).
- `"json.stringify: <type> is not representable in JSON"` for closures, threads, userdata, etc.
- `"json.stringify: nesting too deep (cycle?)"` past 128 levels.
- `"json.stringify: instance has no _tojson metamethod"`
- `"json.stringify: _tojson threw"` if a user-defined metamethod raises.

**Notes**

Floats use a locale-safe `g`-style format. `NaN` and `±Inf` are not representable in JSON; serializing them throws.

### `_tojson` metamethod

To make a class serializable, implement `_tojson()` returning a JSON-encodable value (typically a plain table):

```squirrel
class User {
    name = null
    age = 0

    constructor(name, age) {
        this.name = name
        this.age = age
    }

    function _tojson() {
        return { name = this.name, age = this.age }
    }
}

print(sqgi.json.stringify(User("ada", 30)) + "\n")
// {"name":"ada","age":30}
```

`_tojson` may itself return another instance; the encoder recurses until it reaches a serializable value or hits the depth limit.

---

## Language extensions

SQGI adds two compiler keywords to Squirrel.

### `async` functions

```squirrel
async function name(args) { ... }
async function(args) { ... }   // anonymous
```

Marks a function as asynchronous. Calling it:

1. Allocates a new VM thread for the function body.
2. Returns a Task that settles when the body returns (resolved) or throws (rejected).
3. Begins executing the body until it hits the first `await` or returns.

The returned Task can be `await`ed, chained with `then`/`catch`, or cancelled.

### `await` expression

```squirrel
await expression
```

Only valid inside an `async` function. Evaluates `expression`:

- If it is a Task, suspend the async function until the Task settles. The expression evaluates to the resolved value, or **throws** the rejection.
- If it is not a Task, evaluate to that value (no suspension).

`await` releases the VM until the awaited Task settles, allowing the main loop to dispatch other work.

### Cancellation marker

When a Task is cancelled via `task.cancel(reason)`, the rejection value is:

```squirrel
{ __cancelled = true, reason = <reason> }
```

The recommended catch idiom:

```squirrel
try {
    await long_running()
} catch (e) {
    if (typeof(e) == "table" && ("__cancelled" in e) && e.__cancelled) {
        // cancellation: clean up, possibly rethrow
        return null
    }
    throw e
}
```

---

## Auto-async GIO wrappers

For any GI-exposed class that has both `foo_async(args..., cancellable, callback)` and `foo_finish(async_result)` methods, SQGI automatically adds a `foo_async(args...)` method that returns a Task.

This means GIO calls can be awaited directly without writing `sqgi.gio_async` by hand:

```squirrel
local f = Gio.File.new_for_path("/etc/hostname")
local result = await f.load_contents_async(null)
// result is [contents, etag]
```

Under the hood the wrapper:

1. Allocates a `Gio.Cancellable` and binds it to the Task (so `task.cancel()` propagates).
2. Calls `foo_async(args..., cancellable, ready_cb)`.
3. In `ready_cb`, calls `foo_finish` and resolves/rejects the Task.

The original C-level method is still accessible as `foo_async_raw` if you need to pass an explicit cancellable.

---

## Standard library extensions

SQGI extends Squirrel's built-in math, string, array, table, and base libraries with commonly needed helpers. All methods use `snake_case`, following GLib conventions first and JavaScript conventions second.

### Math globals

Registered in the root table alongside standard Squirrel math functions (`sqrt`, `sin`, `cos`, `atan2`, `pow`, `hypot`, `fmod`, `trunc`, `floor`, `ceil`, `isnan`, `isinf`, `isfinite`, etc.) and constants (`PI`, `TAU`, `HALF_PI`, `E`, `SQRT2`, `LN2`, `LN10`):

| Function | Description |
|---|---|
| `abs(x)` | Absolute value. Preserves full 64-bit `integer` for integer inputs and returns `float` (`fabs`) for float inputs (propagates `NaN`). |
| `round(x [, digits])` | Rounds `x` to the nearest integer (as `float`), or to `digits` decimal places when `digits` is provided (supports positive, `0`, and negative `digits`). |
| `min(a, b, ...)` | Minimum of 2 or more numeric arguments. Preserves `integer` if all arguments are integers; promotes to `float` otherwise; propagates `NaN`. |
| `max(a, b, ...)` | Maximum of 2 or more numeric arguments. Same type-preservation and `NaN` rules as `min`. |
| `clamp(x, low, high)` | Clamps `x` to `[low, high]` (matching GLib `CLAMP`). Preserves `integer` if all 3 arguments are integers; propagates `NaN`. |
| `lerp(a, b, t)` | Linear interpolation `a + (b - a) * t` (returns `float`). |
| `sign(x)` | Sign of `x`: `-1`, `0`, or `1` (preserves `integer`/`float`; propagates `NaN`). |
| `deg2rad(x)` | Converts degrees to radians (`x * PI / 180.0`). |
| `rad2deg(x)` | Converts radians to degrees (`x * 180.0 / PI`). |
| `wrap(x, period)` | Positive modulo wrapping `x` into `[0, period)`. Preserves `integer` when both arguments are integers. Throws if `period <= 0`. |

### String methods and globals

In addition to Squirrel's original string methods (`len`, `tointeger`, `tofloat`, `tostring`, `slice`, `find`, `tolower`, `toupper`), every string provides:

| Method | Description |
|---|---|
| `s.contains(needle)` | Returns `true` if `needle` occurs in `s`. |
| `s.starts_with(prefix)` | Returns `true` if `s` starts with `prefix`. |
| `s.ends_with(suffix)` | Returns `true` if `s` ends with `suffix`. |
| `s.rfind(needle [, from_index])` | Index of the last occurrence of `needle` (at or before `from_index` if given), or `null` if not found. |
| `s.strip([chars])` | Strips leading and trailing ASCII whitespace, or any character in `chars` when provided. Global `strip(s [, chars])` also accepts `chars`. |
| `s.lstrip([chars])` | Strips leading whitespace or characters in `chars`. Global `lstrip(s [, chars])` also accepts `chars`. |
| `s.rstrip([chars])` | Strips trailing whitespace or characters in `chars`. Global `rstrip(s [, chars])` also accepts `chars`. |
| `s.replace(search, replacement [, limit])` | Replaces occurrences of `search` with `replacement`. When `limit` is omitted or `<= 0`, replaces all occurrences (matching `g_string_replace`). |
| `s.split(sep [, max_tokens])` | Splits `s` on exact substring `sep` (matching `g_strsplit` / JS `split`). Empty `sep` splits into single characters. When `max_tokens > 0`, returns at most `max_tokens` elements with the remainder in the last element. *(The legacy global `split(s, seps [, skipempty])` remains unchanged.)* |
| `s.split_lines([keep_ends])` | Splits `s` on `\r\n`, `\n`, and `\r`. Keeps line endings when `keep_ends` is `true`. |
| `s.repeat(count)` | Returns `s` repeated `count` times. Throws if `count < 0`. |
| `s.pad_start(target_len [, pad_str])` | Left-pads `s` with `pad_str` (default `" "`) to at least `target_len`. |
| `s.pad_end(target_len [, pad_str])` | Right-pads `s` with `pad_str` (default `" "`) to at least `target_len`. |

### Array methods

In addition to Squirrel's original array methods (`len`, `append`, `push`, `pop`, `top`, `insert`, `remove`, `resize`, `reverse`, `sort`, `slice`, `extend`, `map`, `apply`, `reduce`, `filter`, `find`, `clear`):

| Method | Description |
|---|---|
| `arr.contains(value)` | Returns `true` if `value` is equal to any element of `arr`. |
| `arr.join([sep])` | Joins elements into a string separated by `sep` (default `","`). `null` elements become `""`. |
| `arr.any([fn])` | Short-circuiting check: returns `true` if any element satisfies `fn(val [, idx [, arr]])`, or is truthy when `fn` is omitted. |
| `arr.all([fn])` | Short-circuiting check: returns `true` if all elements satisfy `fn(val [, idx [, arr]])`, or are truthy when `fn` is omitted. Returns `true` for an empty array. |
| `arr.sum([initial])` | Sums numeric elements (starting from `initial`, default `0`). Preserves `integer` if all values are integers; throws on non-numeric elements. |
| `arr.unique()` | Returns a new array with duplicate elements removed, preserving first-seen order. |
| `arr.flatten([depth])` | Returns a new array with nested arrays flattened up to `depth` levels (default `1`; negative `depth` flattens recursively). |

### Table methods

In addition to Squirrel's original table methods (`len`, `rawget`, `rawset`, `rawdelete`, `rawin`, `clear`, `setdelegate`, `getdelegate`, `filter`, `map`, `keys`, `values`):

| Method | Description |
|---|---|
| `tbl.get(key [, default_val])` | Returns `tbl[key]` if `key` is present in `tbl`, otherwise `default_val` (default `null`). Stored `null` / `false` values are returned as-is. |
| `tbl.update(other, ...)` | Copies all slots from one or more `other` tables into `tbl` in place and returns `tbl`. |
| `tbl.merge(other, ...)` | Returns a new table containing all slots from `tbl` followed by each `other` table without mutating `tbl`. |
| `tbl.entries()` | Returns an array of `[key, value]` pairs. |

### Base globals

| Function | Description |
|---|---|
| `range(stop)` / `range(start, stop [, step])` | Returns an array of integers from `start` (default `0`) up to `stop` (exclusive) by `step` (default `1`). Throws if `step == 0`. |
| `deep_copy(value)` | Recursively copies arrays and tables (preserving shared references and cycles), clones instances when supported, and returns primitives unchanged. |

---

## See also

- [Language tutorial](../language/00-chapter-map.md) — narrative tutorial.
- `demo/` — runnable examples per GI namespace.
- `test/` — exhaustive behavior tests.
- Source of truth: `src/sqgi_async.c`, `src/sqgi_gi_object.c`, `src/sqgi_subclass.c`, `src/sqgi_gerror.c`, `src/sqgi_json.c`, `src/sqgi_import.c`.

### `system.try_file_lock(path)` (since 0.2.2)

Try to acquire an exclusive OS-held lock on a dedicated local coordination file.
Returns an opaque handle on success, `null` for lock contention, and throws for
invalid arguments, permissions, missing parents or other OS errors. Acquisition
never waits for another owner, although filesystem operations can themselves take
time. Use a nonempty UTF-8 path without embedded NUL bytes.

```squirrel
local system = import("system")
local writer = system.try_file_lock(directory + "/writer.lock")
if (writer == null) throw "Workspace is already open in another process"
try {
    // Load and write the journal while retaining writer.
} catch (error) {
    writer.close()
    throw error
}
writer.close()
```

`close()` is idempotent. Garbage collection also closes the handle; retain a
strong reference throughout ownership and close explicitly when finished. The
OS releases ownership on process exit/crash. Handles are not inherited through
exec/normal child-process creation. On Unix, a raw fork without exec would share
the descriptor; this API does not provide fork support.

The file is created if absent (Unix mode 0600, subject to umask), opened without
truncating existing bytes, and **never deleted**. Its mere existence does not mean
it is locked. Do not unlink, rename or replace this coordination file, including
after release: competing processes could otherwise lock different file objects.
Do not use an atomically replaced journal/checkpoint file as the lock target.
Parents must exist. Symlink/reparse-point targets and nonregular files are
rejected; parent directory aliases still follow normal OS path resolution.

Linux/Unix uses nonblocking `flock`; Windows uses nonblocking exclusive
`LockFileEx` over byte zero on a non-inheritable handle. Cooperating writers must
all use this protocol; this does not prevent unrelated code from modifying the
journal. Two separate acquisitions also conflict within the same process. Shared
network filesystem behavior depends on the filesystem and server and is not
qualified by this API's local-filesystem tests. Unix FIFO opens are nonblocking
and rejected rather than hanging. Windows error conditions other than lock
contention throw, including incompatible sharing modes from unrelated programs.

`test/test_file_lock.py` exercises real processes: contention, simultaneous
acquisition, explicit/GC/normal-exit release, forced termination and reacquisition,
Unicode paths, preservation of existing contents, and invalid inputs. Unix also
checks symlink/FIFO rejection and exec inheritance. Windows CI runs the portable
cases natively.
