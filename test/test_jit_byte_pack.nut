// Integer serialization must preserve byte order, embedded zeroes, loop
// state and an existing prefix, including on a hot backedge.
function packBig(value, width) {
    local s = ""
    for (local i = 0; i < width; i++) {
        s = (value & 255).tochar() + s
        value = value >>> 8
    }
    return s
}
function packLittle(value, width) {
    local s = ""
    for (local i = 0; i < width; i++) {
        s += (value & 255).tochar()
        value = value >>> 8
    }
    return s
}
function packFrom(value, width, i, s) {
    for (; i < width; i++) {
        s = (value & 255).tochar() + s
        value = value >>> 8
    }
    return [s, value, i]
}
function nibbles(value, width) {
    local s = ""
    for (local i = 0; i < width; i++) {
        s += (value & 255).tochar()
        value = value >>> 4
    }
    return s
}
// Fail before entering the unbounded test below if a branch at PC zero
// loses its exit offset. Exercise both JZ and a folded comparison (JCMP).
function firstTest(flag) {
    for (; flag;) return true
    return false
}
function firstCompare(i, n) {
    for (; i < n; i++) return true
    return false
}
assert(!firstTest(false) && firstTest(true))
assert(!firstCompare(3, 3) && firstCompare(2, 3))

local bytes = [0x80, 0, 0xff, 4, 3, 2, 1, 0]
local bits = 0x8000ff0403020100
for (local repeat = 0; repeat < 4; repeat++) {
    for (local width = 8; width > 0; --width) {
        local big = packBig(bits, width), little = packLittle(bits, width)
        assert(big.len() == width && little.len() == width)
        for (local i = 0; i < width; ++i) {
            assert(big[i] == bytes[8 - width + i])
            assert(little[i] == bytes[7 - i])
        }
    }
}
for (local b = 0; b < 256; ++b) {
    assert(packBig(b, 1)[0] == b && packLittle(b, 1)[0] == b)
}
local prefix = "x\0"
local partial = packFrom(0x12345678, 6, 3, prefix)
assert(partial[0] == "4Vxx\0" && partial[1] == 0x12 && partial[2] == 6 && prefix == "x\0")
assert(packBig(123, 0) == "" && packLittle(-1, -1) == "")
assert(packLittle(-1, 10) == sqgi.bytes_from_array([255,255,255,255,255,255,255,255,0,0]))
assert(packBig(-1, 10) == sqgi.bytes_from_array([0,0,255,255,255,255,255,255,255,255]))
assert(nibbles(0x1234, 3) == sqgi.bytes_from_array([0x34, 0x23, 0x12]))
// Isolated conversions take the interpreter path even in cold code.
function convert(x) {
    local n = x.tofloat()
    local s = x.tochar()
    return [n, s, x]
}
foreach (x in [-257, -1, 0, 65, 256, 511]) {
    local r = convert(x)
    assert(typeof r[0] == "float" && r[0] == x && r[2] == x)
    assert(r[1].len() == 1 && r[1][0] == (x & 255))
}
assert(convert(65.5)[1] == "A")
local failed = false
try { packBig("invalid", 2) } catch (_) { failed = true }
assert(failed && packBig(0x4142, 2) == "AB")
print("test_jit_byte_pack.nut passed\n")
