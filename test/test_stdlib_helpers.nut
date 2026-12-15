// test/test_stdlib_helpers.nut

function check(cond, msg) {
    if (!cond) throw "[FAIL] " + msg
}

function approx(actual, expected, eps, label) {
    if (isnan(actual) || fabs(actual - expected) > eps) {
        throw format("[FAIL] %s got %.12f expected %.12f", label, actual, expected)
    }
}

function expect_throw(fn, label) {
    local threw = false
    try {
        fn()
    } catch (e) {
        threw = true
    }
    check(threw, "expected error: " + label)
}

function arr_eq(a, b) {
    if (typeof a != "array" || typeof b != "array") return false
    if (a.len() != b.len()) return false
    for (local i = 0; i < a.len(); i++) {
        if (typeof a[i] == "array" && typeof b[i] == "array") {
            if (!arr_eq(a[i], b[i])) return false
        } else if (a[i] != b[i]) {
            return false
        }
    }
    return true
}

// ============================================================
// 1. Math helpers
// ============================================================

// min / max
check(min(3, 5) == 3 && typeof min(3, 5) == "integer", "min int")
check(max(3, 5) == 5 && typeof max(3, 5) == "integer", "max int")
check(min(5, -2, 10, 0) == -2 && typeof min(5, -2, 10, 0) == "integer", "min variadic int")
check(max(5, -2, 10, 0) == 10 && typeof max(5, -2, 10, 0) == "integer", "max variadic int")
check(min(3, 2.5) == 2.5 && typeof min(3, 2.5) == "float", "min mixed promotes float")
check(max(3, 2.5) == 3.0 && typeof max(3, 2.5) == "float", "max mixed promotes float")
local nan_val = sqrt(-1.0)
check(isnan(min(1.0, nan_val)), "min propagates NaN")
check(isnan(max(nan_val, 1.0)), "max propagates NaN")

// clamp
check(clamp(5, 0, 10) == 5 && typeof clamp(5, 0, 10) == "integer", "clamp int inside")
check(clamp(-3, 0, 10) == 0 && typeof clamp(-3, 0, 10) == "integer", "clamp int low")
check(clamp(42, 0, 10) == 10 && typeof clamp(42, 0, 10) == "integer", "clamp int high")
approx(clamp(1.5, 0.0, 1.0), 1.0, 1e-9, "clamp float high")
approx(clamp(-0.5, 0, 1.0), 0.0, 1e-9, "clamp mixed low")
check(isnan(clamp(nan_val, 0.0, 1.0)), "clamp propagates NaN")

// lerp
approx(lerp(10, 20, 0.0), 10.0, 1e-9, "lerp t=0")
approx(lerp(10, 20, 0.25), 12.5, 1e-9, "lerp t=0.25")
approx(lerp(10, 20, 1.0), 20.0, 1e-9, "lerp t=1")
approx(lerp(10, 20, 1.5), 25.0, 1e-9, "lerp extrapolate")

// sign
check(sign(-7) == -1 && typeof sign(-7) == "integer", "sign neg int")
check(sign(0) == 0 && typeof sign(0) == "integer", "sign zero int")
check(sign(9) == 1 && typeof sign(9) == "integer", "sign pos int")
check(sign(-2.5) == -1.0 && typeof sign(-2.5) == "float", "sign neg float")
check(sign(0.0) == 0.0 && typeof sign(0.0) == "float", "sign zero float")
check(sign(2.5) == 1.0 && typeof sign(2.5) == "float", "sign pos float")
check(isnan(sign(nan_val)), "sign NaN")

// deg2rad / rad2deg
approx(deg2rad(180), PI, 1e-9, "deg2rad 180")
approx(deg2rad(90.0), HALF_PI, 1e-9, "deg2rad 90")
approx(rad2deg(PI), 180.0, 1e-9, "rad2deg PI")
approx(rad2deg(deg2rad(37.5)), 37.5, 1e-9, "deg2rad/rad2deg roundtrip")

// abs (preserves float & 64-bit integer)
check(abs(-7) == 7 && typeof abs(-7) == "integer", "abs neg int")
check(abs(7) == 7 && typeof abs(7) == "integer", "abs pos int")
check(abs(-5000000000) == 5000000000 && typeof abs(-5000000000) == "integer", "abs 64-bit int")
approx(abs(-3.5), 3.5, 1e-9, "abs neg float")
check(typeof abs(-3.5) == "float", "abs preserves float type")
check(isnan(abs(nan_val)), "abs propagates NaN")

// round (optional digits)
approx(round(-1.5), -2.0, 1e-9, "round 1-arg")
approx(round(3.14159, 2), 3.14, 1e-9, "round 2 digits")
approx(round(3.14159, 4), 3.1416, 1e-9, "round 4 digits")
approx(round(3.14159, 0), 3.0, 1e-9, "round 0 digits")
approx(round(1234.5, -2), 1200.0, 1e-9, "round negative digits")
check(isnan(round(nan_val, 2)), "round digits propagates NaN")

// wrap
check(wrap(370, 360) == 10 && typeof wrap(370, 360) == "integer", "wrap pos int")
check(wrap(-10, 360) == 350 && typeof wrap(-10, 360) == "integer", "wrap neg int")
check(wrap(360, 360) == 0, "wrap exact period int")
approx(wrap(-90.0, 360.0), 270.0, 1e-9, "wrap neg float")
approx(wrap(725.5, 360.0), 5.5, 1e-9, "wrap pos float")
check(wrap(-1e-17, 1.0) >= 0.0 && wrap(-1e-17, 1.0) < 1.0, "wrap tiny neg float in [0, period)")
expect_throw(@() wrap(5, 0), "wrap period=0")
expect_throw(@() wrap(5.0, -1.0), "wrap period<0")

// ============================================================
// 2. String methods & globals
// ============================================================

check("hello world".contains("world"), "str.contains true")
check(!"hello world".contains("WORLD"), "str.contains case sensitive")
check("hello".contains(""), "str.contains empty")
check(!"".contains("a"), "str.contains empty haystack")

check("foobar".starts_with("foo"), "str.starts_with true")
check(!"foobar".starts_with("bar"), "str.starts_with false")
check("foobar".starts_with(""), "str.starts_with empty")
check(!"hi".starts_with("hello"), "str.starts_with longer prefix")

check("foobar".ends_with("bar"), "str.ends_with true")
check(!"foobar".ends_with("foo"), "str.ends_with false")
check("foobar".ends_with(""), "str.ends_with empty")
check(!"hi".ends_with("hello"), "str.ends_with longer suffix")

check("a/b/c/d".rfind("/") == 5, "str.rfind last slash")
check("a/b/c/d".rfind("/", 4) == 3, "str.rfind with from_index")
check("a/b/c/d".rfind("z") == null, "str.rfind missing")
check("ababab".rfind("ab") == 4, "str.rfind multi-char")
check("abc".rfind("") == 3, "str.rfind empty needle")
check("abc".rfind("", 1) == 1, "str.rfind empty needle with from_index")

// strip / lstrip / rstrip (methods & globals with optional chars)
check("  hi \t\n".strip() == "hi", "str.strip ws")
check("   ".strip() == "", "str.strip all ws")
check("  hi  ".lstrip() == "hi  ", "str.lstrip ws")
check("  hi  ".rstrip() == "  hi", "str.rstrip ws")
check("///a/b///".strip("/") == "a/b", "str.strip custom chars")
check("---hi---".lstrip("-") == "hi---", "str.lstrip custom chars")
check("---hi---".rstrip("-") == "---hi", "str.rstrip custom chars")
check(strip("///a/b///", "/") == "a/b", "global strip custom chars")
check(lstrip("  hi", " ") == "hi", "global lstrip custom chars")
check(rstrip("hi///", "/") == "hi", "global rstrip custom chars")
check(strip("   ") == "", "global strip all ws")

// Multi-byte custom sets use byte values, independent of signed char.
local mixed = "0123456789" + "\x00" + "\xff"
local edges = "\x00" + "123" + "\xff"
check(edges.lstrip(mixed) == "", "custom set includes NUL and high bit")
check((edges+"x"+edges).strip(mixed) == "x", "strip binary boundaries")
check(("xy"+edges).rstrip(mixed) == "xy", "rstrip binary suffix")
check(("0123"+edges).lstrip("0123456789") == edges, "stop at excluded NUL")
check(("1234"+"\xff"+"5678").strip("0123456789") == "\xff", "stop at excluded high byte")

// replace
check("a-b-c".replace("-", "_") == "a_b_c", "str.replace all")
check("a-b-c".replace("-", "_", 1) == "a_b-c", "str.replace limit 1")
check("a-b-c".replace("-", "_", 0) == "a_b_c", "str.replace limit 0 means all")
check("foo bar foo".replace("foo", "quux") == "quux bar quux", "str.replace longer")
check("hello".replace("xyz", "!") == "hello", "str.replace no match")
check("ab".replace("", "-") == "-a-b-", "str.replace empty search")

// split
check(arr_eq("a::b::c".split("::"), ["a", "b", "c"]), "str.split multi-char sep")
check(arr_eq(",a,,b,".split(","), ["", "a", "", "b", ""]), "str.split keeps empty")
check(arr_eq("a:b:c:d".split(":", 2), ["a", "b:c:d"]), "str.split max_tokens=2")
check(arr_eq("a:b:c".split(":", 1), ["a:b:c"]), "str.split max_tokens=1")
check(arr_eq("abc".split(""), ["a", "b", "c"]), "str.split empty sep")
check(arr_eq("abcd".split("", 2), ["a", "bcd"]), "str.split empty sep max_tokens=2")
check(arr_eq("".split(""), []) && arr_eq("".split("", 1), [""]), "empty split with and without limit")
check(arr_eq("aaaaa".split("aa"), ["", "", "a"]), "split non-overlapping matches")
check(arr_eq("abcab".split("abc"), ["", "ab"]), "incomplete separator at end")
check(arr_eq("ab\r\r\ncd\r\n".split("\r\n", 2), ["ab\r", "cd\r\n"]), "bounded CRLF split")
local binaryFields = "left\0\xffmiddle\0\xff"
check(arr_eq(binaryFields.split("\0\xff"), ["left", "middle", ""]), "binary delimiter and final empty token")
check(arr_eq(binaryFields.split("\0\xff", 2), ["left", "middle\0\xff"]), "binary remainder")
check(arr_eq(binaryFields.split("\0\xff", -1), binaryFields.split("\0\xff", 9223372036854775807)),
    "large token bound only limits actual matches")
check(arr_eq("\xff\0x".split("", 2), ["\xff", "\0x"]), "empty separator preserves binary remainder")
check(binaryFields.contains("\xffmiddle\0") && !binaryFields.contains("\0\xffx"), "binary contains at end")
check(binaryFields.replace("\0\xff", "|") == "left|middle|", "binary replace shares bounded search")
local repeated = array(256, "field").join("\0").split("\0")
local byField = {}
byField[repeated[0]] <- 42
check(repeated.len() == 256 && byField.field == 42 && byField[repeated.top()] == 42,
    "early and late split tokens are interchangeable table keys")

// split_lines
check(arr_eq("a\nb\r\nc\rd".split_lines(), ["a", "b", "c", "d"]), "str.split_lines mixed eol")
check(arr_eq("a\nb\n".split_lines(), ["a", "b"]), "str.split_lines trailing nl")
check(arr_eq("a\r\nb\n".split_lines(true), ["a\r\n", "b\n"]), "str.split_lines keep_ends")
check(arr_eq("".split_lines(), []), "str.split_lines empty")

// repeat
check("ab".repeat(3) == "ababab", "str.repeat 3")
check("ab".repeat(0) == "", "str.repeat 0")
check("".repeat(5) == "", "str.repeat empty")
expect_throw(@() "a".repeat(-1), "str.repeat negative")

// pad_start / pad_end
check("42".pad_start(5, "0") == "00042", "str.pad_start zero")
check("42".pad_start(5) == "   42", "str.pad_start default space")
check("42".pad_start(5, "ab") == "aba42", "str.pad_start multi-char")
check("hello".pad_start(3, "0") == "hello", "str.pad_start already long enough")
check("42".pad_start(5, "") == "42", "str.pad_start empty pad")
check("42".pad_end(5, ".") == "42...", "str.pad_end dot")
check("42".pad_end(5) == "42   ", "str.pad_end default space")
check("42".pad_end(5, "xy") == "42xyx", "str.pad_end multi-char")

// ============================================================
// 3. Array methods
// ============================================================

check([1, 2, 3].contains(2), "arr.contains true")
check(![1, 2, 3].contains(4), "arr.contains false")
check(["a", null, "b"].contains(null), "arr.contains null")

check(["a", "b", "c"].join(", ") == "a, b, c", "arr.join custom sep")
check([1, 2, 3].join() == "1,2,3", "arr.join default comma")
check([1, null, "x", true].join("-") == "1--x-true", "arr.join mixed and null")
check([].join(",") == "", "arr.join empty")

// any / all
check([1, 2, 3].any(@(x) x > 2), "arr.any pred true")
check(![1, 2, 3].any(@(x) x > 5), "arr.any pred false")
check([0, false, null, 1].any(), "arr.any no pred true")
check(![0, false, null].any(), "arr.any no pred false")
check(![].any(), "arr.any empty false")

check([2, 4, 6].all(@(x) x % 2 == 0), "arr.all pred true")
check(![2, 3, 6].all(@(x) x % 2 == 0), "arr.all pred false")
check([1, "a", true].all(), "arr.all no pred true")
check(![1, 0, true].all(), "arr.all no pred false")
check([].all(), "arr.all empty true")
check([10, 20, 30].all(@(v, i) v == (i + 1) * 10), "arr.all with index")

// short-circuiting check
local calls = 0;
[1, 2, 3, 4].any(function(x) { calls++; return x == 2 })
check(calls == 2, "arr.any short-circuits")
calls = 0;
[1, 2, 3, 4].all(function(x) { calls++; return x < 2 })
check(calls == 2, "arr.all short-circuits")

// sum
check([1, 2, 3, 4].sum() == 10 && typeof [1, 2, 3, 4].sum() == "integer", "arr.sum int")
approx([1, 2.5, 3].sum(), 6.5, 1e-9, "arr.sum mixed float")
check([].sum() == 0 && typeof [].sum() == "integer", "arr.sum empty")
check([1, 2].sum(10) == 13, "arr.sum with initial")
expect_throw(@() [1, "a"].sum(), "arr.sum non-numeric")

// unique
check(arr_eq([1, 2, 1, 3, 2, 4].unique(), [1, 2, 3, 4]), "arr.unique order preserved")
check(arr_eq(["a", "b", "a"].unique(), ["a", "b"]), "arr.unique strings")
check(arr_eq([].unique(), []), "arr.unique empty")

// flatten
check(arr_eq([1, [2, 3], [4, [5]]].flatten(), [1, 2, 3, 4, [5]]), "arr.flatten default depth 1")
check(arr_eq([1, [2, [3, [4]]]].flatten(2), [1, 2, 3, [4]]), "arr.flatten depth 2")
check(arr_eq([1, [2, [3, [4]]]].flatten(-1), [1, 2, 3, 4]), "arr.flatten deep (-1)")
check(arr_eq([1, [2]].flatten(0), [1, [2]]), "arr.flatten depth 0")

// ============================================================
// 4. Table methods
// ============================================================

local t = { a = 1, b = null, c = false }
check(t.get("a") == 1, "tbl.get existing")
check(t.get("missing") == null, "tbl.get missing default null")
check(t.get("missing", 42) == 42, "tbl.get missing custom default")
check(t.get("b", 42) == null, "tbl.get stored null does not use default")
check(t.get("c", true) == false, "tbl.get stored false does not use default")

local u = { x = 1, y = 2 }
local ret_u = u.update({ y = 20, z = 30 }, { w = 40 })
check(ret_u == u, "tbl.update returns self")
check(u.x == 1 && u.y == 20 && u.z == 30 && u.w == 40, "tbl.update mutates in-place")

local m1 = { a = 1, b = 2 }
local m2 = { b = 20, c = 3 }
local m3 = m1.merge(m2, { d = 4 })
check(m1.b == 2 && !("c" in m1), "tbl.merge does not mutate self")
check(m3.a == 1 && m3.b == 20 && m3.c == 3 && m3.d == 4, "tbl.merge combines all")

local ent = { k1 = 10, k2 = 20 }.entries()
check(ent.len() == 2, "tbl.entries len")
local ent_map = {}
foreach (pair in ent) {
    check(pair.len() == 2, "tbl.entries pair len")
    ent_map[pair[0]] <- pair[1]
}
check(ent_map.k1 == 10 && ent_map.k2 == 20, "tbl.entries values")

// ============================================================
// 5. Base globals: range & deep_copy
// ============================================================

check(arr_eq(range(5), [0, 1, 2, 3, 4]), "range(5)")
check(arr_eq(range(0), []), "range(0)")
check(arr_eq(range(2, 6), [2, 3, 4, 5]), "range(2, 6)")
check(arr_eq(range(0, 10, 3), [0, 3, 6, 9]), "range(0, 10, 3)")
check(arr_eq(range(5, 0, -2), [5, 3, 1]), "range negative step")
check(arr_eq(range(5, 2), []), "range empty positive step")
expect_throw(@() range(0, 5, 0), "range step 0")

// Array iteration must fetch the next element from the current storage.
function walk_changes() {
    local rows = [10, 20], seen = []
    foreach (i, value in rows) {
        seen.append(i).append(value)
        if (i == 0) {
            rows[1] = 21
            for (local j = 0; j < 64; ++j) rows.append(30 + j)
            i = "replaced"
            value = {}
            continue
        }
        if (i == 2) rows.resize(0)
    }
    foreach (unused in rows) throw "empty array visited"
    return seen
}
check(arr_eq(walk_changes(), [0, 10, 1, 21, 2, 30]), "foreach resize and reassignment")

function expired_item() {
    local item = {}
    return item.weakref()
}
local live_item = {}, visited = []
foreach (item in [live_item.weakref(), expired_item(), false])
    visited.append(item)
check(arr_eq(visited, [live_item, null, false]), "foreach resolves weak references")

// The second field can fail independently of the first. Keep the prefix
// visible and let non-array rows use their ordinary indexing behavior.
function collect_fields(rows, out) {
    foreach (row in rows) {
        local key = row[0], value = row[1]
        out.append(key).append(value)
    }
}
local record = ["key", "value"], fields = []
collect_fields([record, [live_item.weakref(), expired_item()], "AZ", {[0] = false, [1] = 0}], fields)
check(arr_eq(fields, ["key", "value", live_item, null, 65, 90, false, 0]), "mixed row types")
foreach (short in [[], [1]]) {
    fields.clear()
    expect_throw(@() collect_fields([record, short, record], fields), "short row")
    check(arr_eq(fields, record), "stop on first missing field")
}
record[1] = "edited"
fields.clear()
collect_fields([record], fields)
check(arr_eq(fields, ["key", "edited"]), "fresh row after failure")

// Each intermediate result can be the last owner of the next slot.
// Exercise the same lookup sites with different receivers and methods.
function make_row(value, method) {
    return { rows = [{ payload = value, read = method }] }
}
function read_row(value, index, method) {
    return make_row(value, method).rows[index].read()
}
local get_payload = function() { return this.payload }
local get_tag = function() { return this.payload.tag }
for (local i = 0; i < 80; ++i) {
    local item = { tag = i }
    check(read_row(item.weakref(), 0, get_payload) == item, "live row and method")
    check(read_row({ tag = i }, 0, get_tag) == i, "fresh receiver and method")
}
check(read_row(expired_item(), 0, get_payload) == null, "expired field in temporary row")
expect_throw(@() read_row({}, 1, get_payload), "missing temporary row")
expect_throw(@() read_row({}, 0, null), "replaced method")
check(read_row(false, 0, get_payload) == false, "lookup after a failed call")

local orig = { a = [1, { b = [2, 3] }], s = "hello" }
local cp = deep_copy(orig)
cp.a[0] = 99
cp.a[1].b.push(4)
check(orig.a[0] == 1 && orig.a[1].b.len() == 2, "deep_copy isolates nested mutations")
check(cp.s == "hello", "deep_copy preserves primitives")
check(deep_copy(42) == 42 && deep_copy(null) == null, "deep_copy scalars")

// cyclic deep_copy
local cyc = { name = "root" }
cyc.self <- cyc
local cyc_copy = deep_copy(cyc)
check(cyc_copy != cyc && cyc_copy.self == cyc_copy && cyc_copy.name == "root", "deep_copy handles table cycle")

local cyc_arr = [1]
cyc_arr.push(cyc_arr)
local cyc_arr_copy = deep_copy(cyc_arr)
check(cyc_arr_copy != cyc_arr && cyc_arr_copy[1] == cyc_arr_copy && cyc_arr_copy[0] == 1, "deep_copy handles array cycle")

print("test_stdlib_helpers.nut passed\n")
