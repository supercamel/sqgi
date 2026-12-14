// The loop entry can be reached after earlier iterations ran in the VM.
class Cursor {
    bytes = null
    offset = 0
    constructor(input) { bytes = input }
    function readBig(width) {
        local n = 0
        for (local i = 0; i < width; i++) n = (n << 8) | bytes[offset++]
        return n
    }
    function readLittle(width) {
        local n = 0
        for (local i = 0; i < width; i++) n = n | (bytes[offset++] << (8 * i))
        return n
    }
    function withPrefix(width, first, initial) {
        local n = initial
        for (local i = first; i < width; i++) n = (n << 8) | bytes[offset++]
        return n
    }
    // A similar loop with a different shift must keep its own semantics.
    function nibbles(width) {
        local n = 0
        for (local i = 0; i < width; i++) n = (n << 4) | bytes[offset++]
        return n
    }
}

local a = Cursor(sqgi.bytes_from_array([0, 128, 1, 2, 3, 255, 4, 5, 6]))
for (local i = 0; i < 4; ++i) {
    a.offset = 0
    assert(a.readBig(2) == 128 && a.offset == 2)
    assert(a.readBig(4) == 0x010203ff && a.offset == 6)
    a.offset = 0
    assert(a.readLittle(2) == 0x8000 && a.offset == 2)
    assert(a.readLittle(4) == 0xff030201 && a.offset == 6)
}
a.offset = 1
assert(a.readBig(8) == 0x80010203ff040506 && a.offset == 9)
a.offset = 1
assert(a.readLittle(8) == 0x060504ff03020180 && a.offset == 9)
a.offset = 2
assert(a.withPrefix(5, 3, 0x7f) == 0x7f0102 && a.offset == 4)
a.offset = 2
assert(a.nibbles(3) == 0x123 && a.offset == 5)
assert(a.readBig(0) == 0 && a.readLittle(-1) == 0 && a.offset == 5)

// Every failing index post-increments exactly once before the VM throws.
foreach (little in [true, false]) {
    local b = Cursor("AB")
    local caught = false
    try {
        if (little) b.readLittle(3)
        else b.readBig(3)
    } catch (_) { caught = true }
    assert(caught && b.offset == 3)
}
local c = Cursor("abc")
c.offset = -1
assert(c.readBig(2) == 0x6361 && c.offset == 1)
c.bytes = [0, 128, 254]
assert(c.readBig(2) == 0x80fe && c.offset == 3)

// Fall back for an observable indexer. Replaying a prefix would double
// the callback count or consume the wrong byte.
local accesses = 0
c.bytes = {}.setdelegate({_get = function(k) { ++accesses; return k + 1 }})
c.offset = 0
assert(c.readLittle(3) == 0x030201 && accesses == 3 && c.offset == 3)
print("test_jit_byte_fold.nut passed\n")
