# Chapter 13 - Standard Library

Before importing any GI namespace, every SQGI script has a full set of built-in functions, constants, and type methods available in the root table. Keeping these in mind avoids reimplementing common helpers by hand.

For exact signatures and edge-case rules, see the [API Reference](../api/README.md#standard-library-extensions).

## 13.1 Math and constants

All math functions and constants live directly in the root table.

### Scalar helpers

```squirrel
// Type-preserving min / max / clamp / abs / sign
local lo = min(10, 3, 7)            // 3 (integer)
local hi = max(10, 3.5)             // 10.0 (float)
local v  = clamp(1.4, 0.0, 1.0)     // 1.0
local a  = abs(-3.5)                // 3.5 (preserves float & 64-bit int)
local s  = sign(-42)                // -1

// Interpolation, angles, wrapping, rounding
local mid = lerp(10, 20, 0.25)      // 12.5
local rad = deg2rad(90)             // HALF_PI
local deg = rad2deg(PI)             // 180.0
local hdg = wrap(-10.0, 360.0)      // 350.0
local r   = round(3.14159, 2)       // 3.14
```

### Geometry, powers, trig, and IEEE-754 checks

| Category | Built-ins |
|---|---|
| Roots & powers | `sqrt`, `cbrt`, `pow`, `hypot`, `exp`, `exp2`, `expm1`, `log`, `log2`, `log10`, `log1p` |
| Rounding & remainder | `floor`, `ceil`, `trunc`, `round(x [, digits])`, `fmod`, `wrap(x, period)` |
| Trigonometry | `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `deg2rad`, `rad2deg` |
| Hyperbolic | `sinh`, `cosh`, `tanh`, `asinh`, `acosh`, `atanh` |
| Predicates | `isnan`, `isinf`, `isfinite` |
| Random | `srand(seed)`, `rand()`, `RAND_MAX` |
| Constants | `PI`, `TAU`, `HALF_PI`, `E`, `SQRT2`, `LN2`, `LN10` |

Prefer `hypot(dx, dy)` over `sqrt(dx * dx + dy * dy)`, and `isnan(x)` / `isfinite(x)` over manual `x != x` checks.

## 13.2 Strings, formatting, and regular expressions

### Formatting

`format(fmt, ...)` builds a string with C `printf`-style specifiers, and `printf(fmt, ...)` prints directly:

```squirrel
local msg = format("step %d: x=%.2f (%s)", 3, 1.234, "ok")
printf("%s\n", msg)
```

### String methods

Every string supports `snake_case` helper methods (see [Chapter 3](03-strings-arrays-and-tables.md#31-strings-revisited) for the full table):

```squirrel
local path = "  /var/log/app.log///  ".strip().rstrip("/")
if (path.starts_with("/var/") && path.ends_with(".log")) {
    local slash = path.rfind("/")
    local name  = path.slice(slash + 1)
    print(name + "\n")              // app.log
}

local cols = "a::b::c".split("::")  // ["a", "b", "c"]
local text = "foo bar foo".replace("foo", "baz")   // "baz bar baz"
local pad  = "42".pad_start(5, "0") // "00042"
local rule = "-".repeat(20)
```

Note that `s.split(sep [, max_tokens])` splits on the exact substring `sep`, whereas the legacy global `split(s, seps [, skipempty])` treats `seps` as a set of single-character delimiters.

### Regular expressions (`regexp`)

Squirrel includes a lightweight `regexp` class for pattern matching and captures:

```squirrel
local re = regexp(@"^([a-z]+)=([0-9]+)$")
local caps = re.capture("port=8080")
if (caps != null) {
    local key = "port=8080".slice(caps[1].begin, caps[1].end)
    local val = "port=8080".slice(caps[2].begin, caps[2].end)
    printf("%s -> %s\n", key, val)
}
```

Use `re.match(s)` for full-string boolean checks and `re.search(s [, start])` to find the first match span.

## 13.3 Collections and base utilities

### `range` and `deep_copy`

```squirrel
local evens = range(0, 10, 2)       // [0, 2, 4, 6, 8]
local down  = range(5, 0, -1)       // [5, 4, 3, 2, 1]

local original = { items = [1, 2], meta = { ok = true } }
local copy = deep_copy(original)
copy.items.push(3)                  // original.items is still [1, 2]
```

`deep_copy(value)` recursively copies nested arrays and tables (and preserves shared references and cycles safely), unlike Squirrel's `clone` operator which is shallow.

### Array and table helpers

```squirrel
local xs = [1, 2, 2, 3]
xs.contains(2)                      // true
xs.unique()                         // [1, 2, 3]
xs.sum()                            // 8
xs.join(", ")                       // "1, 2, 2, 3"
xs.any(@(x) x > 2)                  // true
xs.all(@(x) x > 0)                  // true
[[1, 2], [3, [4]]].flatten(-1)      // [1, 2, 3, 4]

local cfg = { host = "localhost", port = 8080 }
local timeout = cfg.get("timeout", 30)          // 30
local merged  = cfg.merge({ port = 9000 })      // non-mutating
cfg.update({ tls = true })                      // mutates in place
foreach (pair in cfg.entries()) {
    printf("%s = %s\n", pair[0], pair[1].tostring())
}
```

### Runtime globals

- `assert(cond [, msg])` — throws if `cond` is falsy.
- `type(v)` — type name string (`"integer"`, `"float"`, `"string"`, `"array"`, `"table"`, etc.).
- `compilestring(code [, source_name])` — compiles Squirrel source into a closure.
- `collectgarbage()` — forces a garbage collection cycle.

## 13.4 JSON (`sqgi.json`)

SQGI provides a fast built-in JSON parser and serializer under `sqgi.json`:

```squirrel
local data = sqgi.json.parse("{\"ok\":true,\"items\":[1,2,3]}")
local text = sqgi.json.stringify(data)
local pretty = sqgi.json.stringify(data, 2)
```

Custom classes can define a `_tojson()` metamethod to control serialization.

## 13.5 I/O, binary buffers, time, and environment

Squirrel's standard libraries also expose basic synchronous primitives:

- **Files**: `file(path, mode)` with `readn`, `writen`, `readblob`, `writeblob`, `seek`, `tell`, `len`, `flush`, `close`.
- **Binary buffers**: `blob(size)` for mutable byte buffers with typed reads/writes (`readn`, `writen`, `swap2`, `swap4`).
- **Time & environment**: `clock()` (CPU seconds), `time()` (Unix epoch seconds), `date([ts [, fmt]])`, `getenv(name)`, `remove(path)`, `rename(old, new)`.
- **System info**: `import("system")` returns portable OS, CPU, runtime, path, environment, and file-locking helpers (see [API Reference](../api/README.md#importsystem)).

## 13.6 Built-in vs. GLib / Gio

SQGI intentionally keeps the core VM small and delegates OS, Unicode, and async I/O to GLib and Gio:

| Task | Use |
|---|---|
| Scalar math, string slicing/splitting/replacing, JSON, arrays/tables | Built-ins documented above |
| Reading/writing whole files, async I/O, directory traversal | `GLib.file_get_contents`, `GLib.file_set_contents`, `Gio.File` |
| Cross-platform path joining, `dirname`, `basename`, `mkdir -p` | `GLib.build_filenamev`, `GLib.path_get_dirname`, `GLib.path_get_basename`, `GLib.mkdir_with_parents` |
| Monotonic timestamps, wall-clock formatting | `GLib.get_monotonic_time`, `GLib.DateTime` |
| UTF-8 character indexing and case folding | `GLib.utf8_strlen`, `GLib.utf8_substring`, `GLib.utf8_casefold` |
| Checksums, base64, UUIDs, shell/URI quoting | `GLib.compute_checksum_for_string`, `GLib.base64_encode`, `GLib.uuid_string_random`, `GLib.shell_quote` |
| Subprocesses | `Gio.Subprocess` |
