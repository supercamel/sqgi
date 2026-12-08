// test/test_json.nut
//
// Verifies sqgi.json.parse / sqgi.json.stringify type mapping, escaping,
// and error reporting.

function check(cond, msg) { if (!cond) throw "[FAIL] " + msg }

local J = sqgi.json

// ── Primitives ────────────────────────────────────────────────────────────
check(J.parse("null") == null, "null")
check(J.parse("true") == true, "true")
check(J.parse("false") == false, "false")
check(J.parse("0") == 0, "zero")
check(J.parse("42") == 42, "int")
check(J.parse("-17") == -17, "neg int")
check(J.parse("3.14") > 3.13 && J.parse("3.14") < 3.15, "float")
check(J.parse("1e3") == 1000.0, "exponent")
check(J.parse("\"hello\"") == "hello", "string")
check(J.parse("\"\"") == "", "empty string")

// ── Escapes ───────────────────────────────────────────────────────────────
check(J.parse("\"a\\nb\"") == "a\nb", "newline escape")
check(J.parse("\"a\\tb\"") == "a\tb", "tab escape")
check(J.parse("\"\\\"\"") == "\"", "quote escape")
check(J.parse("\"\\\\\"") == "\\", "backslash escape")
check(J.parse("\"\\u0041\"") == "A", "\\u escape")
// Surrogate pair → 😀 (U+1F600) → 4 UTF-8 bytes
local emoji = J.parse("\"\\uD83D\\uDE00\"")
check(emoji.len() == 4, "surrogate pair length")

// ── Arrays ────────────────────────────────────────────────────────────────
local a = J.parse("[]")
check(typeof(a) == "array" && a.len() == 0, "empty array")
a = J.parse("[1,2,3]")
check(a.len() == 3 && a[0] == 1 && a[2] == 3, "int array")
a = J.parse("[1, [2, [3]]]")
check(a[1][1][0] == 3, "nested arrays")

// ── Objects ───────────────────────────────────────────────────────────────
local o = J.parse("{}")
check(typeof(o) == "table" && o.len() == 0, "empty object")
o = J.parse("{\"a\":1,\"b\":\"two\"}")
check(o.a == 1 && o.b == "two", "object access")

// ── Whitespace ────────────────────────────────────────────────────────────
o = J.parse("  {\n  \"x\" : 1 ,\n  \"y\" : 2\n}\n")
check(o.x == 1 && o.y == 2, "whitespace tolerated")

// ── stringify primitives ──────────────────────────────────────────────────
check(J.stringify(null) == "null", "stringify null")
check(J.stringify(true) == "true", "stringify true")
check(J.stringify(42) == "42", "stringify int")
check(J.stringify(-1) == "-1", "stringify neg int")
check(J.stringify("hi") == "\"hi\"", "stringify string")
check(J.stringify("a\nb") == "\"a\\nb\"", "escape newline")
check(J.stringify("\t") == "\"\\t\"", "escape tab")
check(J.stringify("\"") == "\"\\\"\"", "escape quote")

// ── stringify containers ──────────────────────────────────────────────────
check(J.stringify([]) == "[]", "empty array")
check(J.stringify([1,2,3]) == "[1,2,3]", "int array compact")
check(J.stringify({}) == "{}", "empty object")
local s = J.stringify({a=1})
check(s == "{\"a\":1}", "single-key object; got: " + s)

// ── Pretty-print ──────────────────────────────────────────────────────────
local pretty = J.stringify([1, 2], 2)
check(pretty == "[\n  1,\n  2\n]", "pretty array; got: " + pretty)

// ── Round-trip a complex value ────────────────────────────────────────────
local original = {
    name = "SQGI",
    version = 0.1,
    tags = ["scripting", "glib", "gobject"],
    nested = { a = [1, 2, 3], b = null, ok = true }
}
local s2 = J.stringify(original)
local back = J.parse(s2)
check(back.name == "SQGI", "rt name")
check(back.version > 0.09 && back.version < 0.11, "rt version")
check(back.tags.len() == 3, "rt tags")
check(back.tags[1] == "glib", "rt tags[1]")
check(back.nested.a[2] == 3, "rt nested.a[2]")
check(back.nested.b == null, "rt nested.b")
check(back.nested.ok == true, "rt nested.ok")

// ── Errors ────────────────────────────────────────────────────────────────
function throws(fn) {
    try { fn(); return false } catch (e) { return true }
}
check(throws(function(){ J.parse("") }), "empty input throws")
check(throws(function(){ J.parse("{") }), "unterminated object throws")
check(throws(function(){ J.parse("[1,]") }), "trailing comma throws")
check(throws(function(){ J.parse("nope") }), "bad literal throws")
check(throws(function(){ J.parse("1 2") }), "trailing garbage throws")
check(throws(function(){ J.parse("\"unterminated") }), "unterminated string throws")
check(throws(function(){ J.parse("\"\\x\"") }), "bad escape throws")

// Cycle detection (recursion-cap)
local cyc = {}
cyc.cycle_ref <- cyc
check(throws(function(){ J.stringify(cyc) }), "cycle throws")

// NaN / Inf
check(throws(function(){ J.stringify(0.0/0.0) }), "NaN throws")
check(throws(function(){ J.stringify(1.0/0.0) }), "Inf throws")

// ── _tojson metamethod ───────────────────────────────────────────────────
class Point {
    x = 0
    y = 0
    constructor(a, b) { x = a; y = b }
    function _tojson() { return { x = x, y = y } }
}
local p = Point(3, 4)
local js = J.parse(J.stringify(p))
check(js.x == 3 && js.y == 4, "_tojson works")

// ── Float formatting (Schubfach) & Clinger parser edge cases ─────────────
foreach (fv in [0.0, -0.0, 1.0, -1.0, 100.0, 0.1, 0.2, 0.3, 12.5, -3.25,
                1e-4, 1e-5, 1e15, 1e16, 1e20, 5e-324, 2.2250738585072014e-308,
                1.7976931348623157e308]) {
    local encoded = J.stringify(fv)
    check(encoded.find(".") != null || encoded.find("e") != null || encoded.find("E") != null,
          "float preserves fractional/exp marker: " + encoded)
    local decoded = J.parse(encoded)
    check(typeof(decoded) == "float" && decoded == fv,
          "float roundtrip exact: " + encoded)
}
// Negative zero sign preserved
check(J.stringify(-0.0) == "-0.0", "negative zero stringifies as -0.0")
// Clinger boundary decimals (<= 15 digits, <= 22 frac digits) & std::from_chars fallbacks
check(J.parse("0.0000000000000000000001") == 1e-22, "22 frac digits")
check(J.parse("0.00000000000000000000001") == 1e-23, "23 frac digits fallback")
check(J.parse("9007199254740991.0") == 9007199254740991.0, "2^53-1 float")
check(J.parse("9007199254740992.0") == 9007199254740992.0, "2^53 float")
check(J.parse("1e22") == 1e22 && J.parse("1e23") == 1e23, "exp 22/23")
check(J.parse("1e-22") == 1e-22 && J.parse("1e-23") == 1e-23, "exp -22/-23")

// ── Numeric array fast-loop edge cases & malformed inputs ────────────────
local mixed = J.parse("[0,-0,1,-1,9223372036854775807,-9223372036854775808,9223372036854775808,1.5,-0.125,1e10,true,\"s\",null]")
check(mixed.len() == 13 && mixed[0] == 0 && mixed[4] == 9223372036854775807 &&
      mixed[5] == (-9223372036854775807 - 1) && typeof(mixed[6]) == "float" &&
      mixed[7] == 1.5 && mixed[8] == -0.125 && mixed[9] == 1e10 &&
      mixed[10] == true && mixed[11] == "s" && mixed[12] == null, "mixed numeric array")
foreach (bad in ["[01]", "[-01]", "[1.]", "[-,1]", "[1e]", "[1e+]", "[1,2,]",
                 "[1 2]", "[1.2.3]", "[--1]", "[+1]", "[.5]"]) {
    check(throws(function(){ J.parse(bad) }), "malformed numeric array throws: " + bad)
}

// ── val_cache (>= 512B inputs), NewSlotStrMove rehash & duplicate keys ───
local big_parts = ["["]
for (local i = 0; i < 40; i++) {
    if (i > 0) big_parts.append(",")
    big_parts.append("{\"tag\":\"route\",\"dup\":\"old\",\"dup\":\"new\",\"esc\":\"h\\u0065llo\",\"plain\":\"hello\",\"k0\":0,\"k1\":1,\"k2\":2,\"k3\":3,\"k4\":4,\"k5\":5,\"k6\":6,\"k7\":7,\"k8\":8,\"k9\":9,\"idx\":" + i + "}")
}
big_parts.append("]")
local big_json = ""
foreach (part in big_parts) big_json += part
check(big_json.len() > 512, "big_json exceeds val_cache threshold")
local parsed_big = J.parse(big_json)
check(parsed_big.len() == 40, "parsed_big len")
check(parsed_big[0].tag == "route" && parsed_big[39].tag == "route", "val_cache repeated short string")
check(parsed_big[0].dup == "new" && parsed_big[39].dup == "new", "duplicate key overwrite")
check(parsed_big[0].esc == "hello" && parsed_big[0].esc == parsed_big[0].plain, "escaped vs plain string")
check(parsed_big[39].k9 == 9 && parsed_big[39].idx == 39, "table rehash > 8 keys")
// Uninterned JSON string value used as table key and in switch
local lookup_tbl = {}
lookup_tbl[parsed_big[0].tag] <- 77
check(lookup_tbl["route"] == 77, "JSON uninterned string as table key")
local sw = 0
switch (parsed_big[0].plain) {
    case "hello": sw = 1; break
}
check(sw == 1, "JSON uninterned string in switch")

print("[OK] test_json passed\n")
