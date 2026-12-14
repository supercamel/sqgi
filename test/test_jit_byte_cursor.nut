// Match by operations, independent of the class, field and method names.
class Stream {
    input = null
    at = 0
    limit = 0
    other = 0
    constructor(bytes) { input = bytes; limit = bytes.len() }
    function advance(k) {
        if (k < 0 || k > limit - at) throw "invalid advance"
        at += k
    }
    function checkedBig(k) {
        if (k < 0 || k > limit - at) throw "big range"
        local x = 0
        for (local j = 0; j < k; j++) x = (x << 8) | input[at++]
        return x
    }
    function checkedLittle(k) {
        if (k < 0 || k > limit - at) throw "little range"
        local x = 0
        for (local j = 0; j < k; j++) x = x | (input[at++] << (8 * j))
        return x
    }
    // Near matches must keep the original comparison, store, and index.
    function strict(k) {
        if (k < 0 || k >= limit - at) throw "strict"
        at += k
    }
    function differentField(k) {
        if (k < 0 || k > limit - at) throw "other"
        other += k
    }
    function differentIndex(k) {
        if (k < 0 || k > limit - at) throw "other"
        local x = 0
        for (local j = 0; j < k; j++) x = (x << 8) | input[other++]
        return x
    }
}

local s = Stream(sqgi.bytes_from_array([0,128,1,2,3,255,4,5,6]))
for (local i = 0; i < 32; ++i) {
    s.at = 0
    assert(s.advance(1) == null && s.at == 1)
    assert(s.checkedBig(8) == 0x80010203ff040506 && s.at == 9)
    s.at = 1
    assert(s.checkedLittle(8) == 0x060504ff03020180 && s.at == 9)
    s.at = 0
    assert(s.checkedBig(2) == 128 && s.at == 2)
    assert(s.checkedLittle(4) == 0xff030201 && s.at == 6)
    s.advance(3)
    assert(s.checkedBig(0) == 0 && s.checkedLittle(0) == 0 && s.at == 9)
    s.advance(0)
}
foreach (k in [-1, 9, 0x7fffffffffffffff]) {
    s.at = 1
    foreach (method, message in {advance="invalid advance", checkedBig="big range", checkedLittle="little range"}) {
        local caught = null
        try { s[method](k) } catch (e) { caught = e }
        assert(caught == message && s.at == 1)
    }
}
s.at = 1
for (local i = 0; i < 8; ++i) {
    local caught = null
    try { s.strict(8) } catch (e) { caught = e }
    assert(caught == "strict" && s.at == 1)
    s.other = 0
    s.differentField(2)
    assert(s.differentIndex(2) == 0x0102 && s.at == 1 && s.other == 4)
}

// A lying limit passes the explicit check. Each indexed read, including
// the failing read, must post-increment once in the fallback path.
foreach (method in ["checkedBig", "checkedLittle"]) {
    local b = Stream("AB")
    b.limit = 4
    local caught = false
    try { b[method](4) } catch (e) { caught = true }
    assert(caught && b.at == 3)
    b.at = -1
    assert(b[method](2) == (method == "checkedBig" ? 0x4241 : 0x4142) && b.at == 1)
    b.at = 0
    local calls = 0
    b.input = {}.setdelegate({_get = function(k) { ++calls; return k + 1 }})
    assert(b[method](3) == (method == "checkedBig" ? 0x010203 : 0x030201))
    assert(calls == 3 && b.at == 3)
}
local bound = Stream("xy")
local advanceBound = s.advance.bindenv(bound)
s.at = 0
advanceBound(1)
assert(bound.at == 1 && s.at == 0)
s.advance(1.5)
assert(s.at == 1.5)
s.at = 0x7ffffffffffffffe
s.limit = 0x7fffffffffffffff
s.advance(1)
assert(s.at == s.limit)

// Interpreter field arithmetic must preserve old and new expression values,
// wrapping, key aliases and delegated access.
function update(obj, key) {
    assert(obj[key]++ == 3 && ++obj[key] == 5)
    assert(obj[key]-- == 5 && --obj[key] == 3)
    assert((obj[key] *= 3) == 9 && (obj[key] -= 2) == 7)
    assert((obj[key] += obj[key]) == 14 && obj[key] == 14)
    obj[key] = 0x7fffffffffffffff
    assert(++obj[key] == 0x8000000000000000)
}
s.at = 3
update(s, "at")
update({at = 3}, "at")
local reads = 0, writes = 0, held = 3
local proxy = {}.setdelegate({
    _get = function(k) { ++reads; return held },
    _set = function(k, v) { ++writes; held = v }
})
assert(proxy.at++ == 3 && held == 4 && reads == 1 && writes == 1)
print("test_jit_byte_cursor.nut passed\n")
