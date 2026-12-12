function check(value, message) {
    if (!value) throw "kernel bytes: " + message
}

function fails(fn, expected) {
    local message = null
    try { fn() } catch (e) { message = e.tostring() }
    check(message != null && message.find(expected) != null, "expected " + expected + ", got " + message)
}

local m = sqgi.kernel.compile(@"
    function octet(in text: u8[], offset: i64): i64 { return text[offset] }
    export function size(text: u8[]): i64 { return text.len() }
    export function at(text: u8[], i: i64): i64 { return octet(text, i) }
    export i64 tail(in u8 text[4]) { return octet(text, text.len()-1); }
    export function pair(a: u8[], b: u8[]): i64 { return a[0] * 256 + b[b.len()-1] }
    export function copy(inout dst: i64[], text: u8[]) {
        for (local i = 0; i < dst.len(); i++) { dst[i] = text[i] }
    }
    struct Offset { value: i64 }
    function pos(offset: Offset): i64 { return offset.value }
    export function indexed(text: u8[], offsets: Offset[]): i64 {
        return text[pos(offsets[pos(offsets[0])])]
    }
    class Reader {
        offset: i64
        in function read(text: u8[]): i64 { return octet(text, this.offset) }
    }
    export async function scan(inout dst: i64[], a: u8[], b: u8[4], c: u8[]): i64 {
        local sum = 0
        for (local i = 0; i < a.len(); i++) { sum += a[i] }
        dst[0] = sum
        return b[3] + octet(c, c.len()-1)
    }
", "bytes.sqk")

local raw = "A\x00\x80\xff"
check(m.size("") == 0 && m.size(raw) == 4, "byte lengths")
check(m.size("é") == 2 && m.at("é", 0) == 195 && m.at("é", 1) == 169, "UTF-8 bytes")
check(m.at(raw, 0) == 65 && m.at(raw, 1) == 0 && m.at(raw, 2) == 128 && m.tail(raw) == 255,
      "embedded NUL, high bytes and fixed extents")
check(m.pair(raw, raw) == 65 * 256 + 255, "shared input")
local reader = m.Reader()
reader.offset = 3
check(reader.read(raw) == 255, "class method")
local offsets = m.array("Offset", 2)
offsets.set(0, { value = 1 })
offsets.set(1, { value = 2 })
check(m.indexed(raw, offsets) == 128, "nested helpers with struct arguments inside byte index")
local out = m.array("i64", 4)
fails(function() { m.copy(out, out) }, "expected string")
check(out.get(0) == 0, "host argument errors precede effects")
fails(function() { m.copy(out, "xy") }, "out of bounds")
check(out.get(0) == 120 && out.get(1) == 121 && out.get(2) == 0, "effects before bounds failure")
fails(function() { m.at("", 0) }, "octet: array index out of bounds")
fails(function() { m.at(raw, raw.len()) }, "out of bounds")
fails(function() { m.at(raw, -1) }, "out of bounds")
fails(function() { m.tail("abc") }, "extent mismatch")
fails(function() { m.tail("abcde") }, "extent mismatch")
fails(function() { m.size(null) }, "expected string")
fails(function() { m.size([65]) }, "expected string")
fails(function() { m.array("u8", 4) }, "unknown array element type")
local bound = m.at.bindenv({})
check(bound(raw, 3) == 255, "regular VM adapter")
setdebughook(function(event, source, line, name) {})
local through_hook = m.at(raw, 2)
setdebughook(null)
check(through_hook == 128, "debug hook adapter")

foreach (bad in [
    "export function f(inout a: u8[]) {}",
    "export void f(inout u8 a[8]) {}",
    "export function f(a: u8[]) { a[0] = 1 }",
    "export function f(a: u8[]) { a[0]++ }",
    "export function f(a: u8[]) { a[0] += 1 }",
    "export function f(a: u8) {}",
    "export function f(): u8 { return 1 }",
    "export function f() { local a: u8[8] }",
    "class C { field: u8 }",
    "function g(a: i64[]) {} export function f(a: u8[]) { g(a) }",
    "function g(a: u8[]) {} export function f(a: i64[]) { g(a) }",
    "function g(a: u8[2]) {} export function f(a: u8[]) { g(a) }",
    "function g(inout a: i64[]) {} export function f(a: u8[]) { g(a) }"
]) {
    fails(function() { sqgi.kernel.compile(bad, "reject.sqk") }, "reject.sqk")
}

local GLib = import("GLib")
local loop = GLib.MainLoop.new(null, false)
local failure = null
async function run() {
    fails(function() { m.scan(out, raw, "", raw) }, "extent mismatch")
    fails(function() { m.scan(out, raw, raw, out) }, "expected string")
    out.set(0, 0)
    local text = raw
    for (local i = 0; i < 15; i++) text += text
    local task = m.scan(out, text, raw, "x" + raw)
    text = null
    collectgarbage()
    local result = await task
    check(result == 510 && out.get(0) == (65 + 128 + 255) * 32768, "async byte snapshots and result")
    local error = null
    try { await m.scan(out, "", raw, "") } catch (e) { error = e.tostring() }
    check(error != null && error.find("out of bounds") != null, "async empty input error")
    check(out.get(0) == 0, "async effects and lock release")
}
run().then(function(_) { loop.quit() }).catch(function(e) { failure = e; loop.quit() })
loop.run()
if (failure != null) throw failure
print("kernel byte buffers passed\n")
