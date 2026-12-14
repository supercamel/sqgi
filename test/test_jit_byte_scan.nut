// Use a fresh loop value for every byte, including embedded NUL and 0xff.
function printable(s) {
    if (typeof s != "string") return false
    foreach (c in s) if ((c < 32 && c != 9) || c > 126) return false
    return true
}

function checker(set) {
    return function(s) {
        if (typeof s != "string" || !s.len()) return false
        foreach (c in s) if (c < 33 || c > 126 || !set[c]) return false
        return true
    }
}

local set = array(127, true)
set[58] = false
local token = checker(set)
assert(!token("") && printable("") && !printable(123))
foreach (short in ["A", "AB", "ABC"]) assert(printable(short) && token(short))
for (local i = 0; i < 256; ++i) {
    local ch = sqgi.bytes_from_array([i])
    foreach (s in [ch+"abc", "ab"+ch+"cd", "abc"+ch]) {
        assert(printable(s) == (i == 9 || (i >= 32 && i <= 126)))
        assert(token(s) == (i >= 33 && i <= 126 && i != 58))
    }
}

// Shared bytecode must not capture the first closure's array or its elements.
local other = checker(array(127, true))
assert(!token("ab:cd") && other("ab:cd"))
set[58] = true
assert(token("ab:cd"))
set[58] = 0
assert(!token("ab:cd"))
set[58] = "truthy"
assert(token("ab:cd"))
set.resize(100)
local caught = false
try { token("AAzA") } catch (_) { caught = true }
assert(caught)

// Preserve a bounds error even when the later comparison always rejects.
local small = array(70, true)
local required = function(s) {
    foreach (c in s) if (!small[c] || c > 67) return false
    return true
}
assert(required("AA") && !required("AD"))
caught = false
try { required("ABz") } catch (_) { caught = true }
assert(caught)
function containsZero(s) {
    foreach (c in s) if (c == 0) return true
    return false
}
assert(!containsZero("abc") && containsZero("a\0b") && !containsZero(""))

// Operations with user-visible effects must run once per byte.
local calls = 0
local obj = { _get = function(key) { ++calls; return key != 98 } }
local dynamic = checker({}.setdelegate(obj))
assert(!dynamic("AAAbZ") && calls == 4)

// A lookup can change the captured value. Never replay the first byte when
// switching from the interpreter to a scan of the remaining bytes.
local transitions = 0
local switches = null
local afterSwitch = function(s) {
    foreach (c in s) if (!switches[c]) return false
    return true
}
local resetSwitch = function() {
    switches = {}.setdelegate({ _get = function(key) {
        ++transitions
        switches = ::array(256, true)
        switches[65] = false
        return true
    } })
}
resetSwitch()
assert(afterSwitch("AB") && transitions == 1)
resetSwitch()
assert(!afterSwitch("ABA") && transitions == 2)

local count = 0
local counted = function(s) {
    foreach (c in s) {
        ++count
        if (c == 0) return false
    }
    return true
}
assert(!counted("abc\0def") && count == 4)
function noZero(xs) {
    foreach (v in xs) if (v == 0) return false
    return true
}
assert(noZero("abcde") && noZero([65, 66, 9]) && !noZero([65, 66, 0]))

// A bounded search must work inside a function with an exceptional exit,
// even if the whole function cannot be compiled.
function zeroAt(bytes, i, limit) {
    while (i < limit && bytes[i] != 0) ++i
    if (i == limit) throw "missing terminator"
    return i
}
function highByteAt(bytes, i, limit) {
    while (i < limit && bytes[i] != 255) i++
    if (i == limit) throw "missing high byte"
    return i
}
function outsideByteRange(bytes, i, limit) {
    while (i < limit && bytes[i] != 256) ++i
    return i
}
local binary = "A\0B\xff" + "CD\0\xff"
for (local n = 0; n < 128; ++n) {
    assert(zeroAt(binary, 0, 8) == 1 && zeroAt(binary, 1, 8) == 1)
    assert(zeroAt(binary, 2, 7) == 6 && highByteAt(binary, 4, 8) == 7)
    assert(highByteAt(binary, 0, 8) == 3 && outsideByteRange(binary, 0, 8) == 8)
}
foreach (start in [0, 1, 2, 3, 4]) {
    caught = false
    try { zeroAt("abcd\0", start, 4) }
    catch (e) { caught = e == "missing terminator" }
    assert(caught)
}
assert(zeroAt("A\0B", -1, 3) == 1 && zeroAt("", 1, 0) == 1)
assert(zeroAt("AB\0", 0, 12) == 2)
caught = false
try { zeroAt("ABC", 0, 12) } catch (e) { caught = e != "missing terminator" }
assert(caught)
assert(zeroAt([4, 3, 2, 0], 0, 4) == 3)
local visits = []
local indexed = {}.setdelegate({_get = function(k) {
    visits.append(k)
    return k == 4 ? 0 : k
}})
assert(zeroAt(indexed, 1, 10) == 4 && visits.join(",") == "1,2,3,4")
print("test_jit_byte_scan.nut passed\n")
