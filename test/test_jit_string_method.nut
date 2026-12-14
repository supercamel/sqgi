// Read up to a delimiter. The cursor must only move after slice succeeds.
class TokenStream {
    buffer = null
    offset = 0
    boundary = 0
    other = 0
    constructor(input) { buffer = input; boundary = input.len() }
    function nextZero() {
        local b = buffer, i = offset, n = boundary
        while (i < n && b[i] != 0) ++i
        if (i >= n) throw "missing zero"
        local result = b.slice(offset, i)
        offset = i + 1
        return result
    }
    function nextHigh() {
        local b = buffer, i = offset, n = boundary
        while (i < n && b[i] != 255) i++
        if (i >= n) throw "missing high byte"
        local result = b.slice(offset, i)
        offset = i + 1
        return result
    }
    function otherStore() {
        local b = buffer, i = offset, n = boundary
        while (i < n && b[i] != 0) ++i
        if (i >= n) throw "absent"
        local result = b.slice(offset, i)
        other = i + 1
        return result
    }
    function otherStart() {
        local b = buffer, i = offset, n = boundary
        while (i < n && b[i] != 0) ++i
        if (i >= n) throw "absent"
        local result = b.slice(other, i)
        offset = i + 1
        return result
    }
}

local bytes = sqgi.bytes_from_array([0,65,0,128,255,0,13,10,0])
local s = TokenStream(bytes)
for (local i = 0; i < 32; ++i) {
    s.offset = 0
    assert(s.nextZero() == "" && s.offset == 1)
    assert(s.nextZero() == "A" && s.offset == 3)
    assert(s.nextHigh() == bytes.slice(3,4) && s.offset == 5)
    assert(s.nextZero() == "" && s.offset == 6)
    assert(s.nextZero() == "\r\n" && s.offset == 9)
    s.offset = 0
    assert(s.nextHigh() == bytes.slice(0,4) && s.offset == 5)
    s.offset = 1; s.other = 0
    assert(s.otherStore() == "A" && s.other == 3 && s.offset == 1)
    s.other = 0
    assert(s.otherStart() == bytes.slice(0,2) && s.offset == 3)
}
local readBound = s.nextZero.bindenv(s)
assert(readBound() == bytes.slice(3,5) && s.offset == 6)
foreach (n in [5,6,7,8]) {
    s.boundary = n
    local caught = null
    try { s.nextZero() } catch (e) { caught = e }
    assert(caught == "missing zero" && s.offset == 6)
}
s.boundary = 0x7fffffffffffffff
assert(s.nextZero() == "\r\n" && s.offset == 9)
local failed = false
try { s.nextZero() } catch (e) { failed = true }
assert(failed && s.offset == 9)
s.offset = -1
local negative = s.nextZero()
assert(negative == "" && s.offset == 0)
s.boundary = 9
s.buffer = [97,98,0]
local pair = s.nextZero()
assert(pair.len() == 2 && pair[0] == 97 && pair[1] == 98 && s.offset == 3)
local calls = 0
s.offset = 0
s.buffer = {slice = function(a,b) { ++calls; throw "custom slice" }}
s.buffer.setdelegate({_get = function(i) { ++calls; return i == 2 ? 0 : 97 }})
local caught = null
try { s.nextZero() } catch (e) { caught = e }
assert(caught == "custom slice" && s.offset == 0 && calls == 4)

function trimLiteral(text) { return text.strip(" \t") }
function trimLeft(text) { return text.lstrip() }
function trimRight(text) { return text.rstrip("0123456789") }
function trimBytes(text) { return text.strip("\x00\xff") }
function trimDynamic(text, chars) { return text.strip(chars) }
for (local i = 0; i < 32; ++i) {
    assert(trimLiteral(" \tfoo\n \t") == "foo\n")
    assert(trimLiteral(" \t") == "" && trimLiteral("") == "")
    assert(trimLiteral(bytes) == bytes)
    assert(trimLeft("\r\n x ") == "x ")
    assert(trimRight("01xy20") == "01xy")
    assert(trimBytes(bytes) == bytes.slice(1,8))
    assert(trimDynamic("++foo++", "+") == "foo")
}
calls = 0
local obj = {strip = function(chars) { ++calls; return chars }}
assert(trimLiteral(obj) == " \t" && calls == 1)
// Full and ranged conversion touch ASCII letters only, including after NUL.
// Mutating a result with += must never modify an unchanged input.
local original = [], lower = [], upper = []
for (local i = 0; i < 256; ++i) {
    original.append(i)
    lower.append(i >= 65 && i <= 90 ? i + 32 : i)
    upper.append(i >= 97 && i <= 122 ? i - 32 : i)
}
local all = sqgi.bytes_from_array(original)
assert(all.tolower() == sqgi.bytes_from_array(lower))
assert(all.toupper() == sqgi.bytes_from_array(upper))
assert(all.tolower(65, -165) == all.tolower())
assert(all.toupper(97, 123) == all.toupper())
assert("AaBb".tolower(1,1) == "AaBb" && "AaBb".toupper(-2) == "AaBB")
assert("ABC".tolower(1,2) == "AbC" && "abc".toupper(1,2) == "aBc")
foreach (bad in [[-4,1], [2,1], [1,4]]) {
    local error = null
    try { "abc".toupper(bad[0],bad[1]) } catch (e) { error = e }
    assert(error == (bad[0] == 2 ? "wrong indexes" : "slice out of range"))
}
local input = "xyzz".slice(1)
local copy = input.tolower()
copy += "!"
assert(input == "yzz" && copy == "yzz!")
print("test_jit_string_method.nut passed\n")
