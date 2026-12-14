// Network and little-endian byte loads, including embedded NULs.
function network(s, p) { return (s[p] << 8) | s[p+1] }
function little(s, p) { return s[p] | (s[p+1] << 8) | (s[p+2] << 16) | (s[p+3] << 24) }
function message(s, p) {
    local n = (s[p+1] << 24) | (s[p+2] << 16) | (s[p+3] << 8) | s[p+4]
    if (n < 4) throw "invalid message"
    return n - 4
}
function pair(s, p, q) {
    local a = (s[q] << 16) | (s[p+1] << 8) | s[p+2]
    local b = s[p] | (s[p+1] << 8)
    return a + b
}
local packet = "D\0\x80\xfe\xff"
for (local i = 0; i < 200; ++i) {
    assert(network(packet, 3) == 0xfeff)
    assert(little(packet, 1) == 0xfffe8000)
    assert(message(packet, 0) == 0x80fefb)
    assert(pair(packet, 1, 1) == 0x80fe + 0x8000)
    assert(pair(packet, 1, 4) == 0xff80fe + 0x8000)
}

// Exercise every width, using an independent loop for the expected value.
local bytes = "\xff\x00\x81\xfc\x7f\x6e\x01\x8a\xff"
foreach (reverse in [true, false]) {
    for (local n = 2; n <= _intsize_; ++n) {
        local expr = ""
        for (local i = 0; i < n; ++i) {
            local bits = 8 * (reverse ? i : n - i - 1)
            local term = i == 0 ? "s[p]" : "s[p+" + i + "]"
            if (bits) term = "(" + term + " << " + bits + ")"
            expr += (i ? " | " : "") + term
        }
        local read = compilestring("return function(s,p) { return " + expr + " }")()
        for (local p = 0; p <= bytes.len() - n; ++p) {
            local expected = 0
            for (local j = 0; j < n; ++j)
                expected = (expected << 8) | bytes[p + (reverse ? n - j - 1 : j)]
            assert(read(bytes, p) == expected)
        }
        for (local end = 0; end < n; ++end) {
            local threw = false
            try { read(bytes.slice(0, end), 0) } catch (e) { threw = true }
            assert(threw)
        }
    }
}

local why = null
try { message("D\0\0\0\x03", 0) } catch (e) { why = e }
assert(why == "invalid message")
local short = false
try { message("D\0\0\0", 0) } catch (e) { short = true }
assert(short)
assert(network("ab", -1) == 0x6261)
assert(network([257, 258], 0) == ((257 << 8) | 258))
assert(little([1, 2, 3, 4], 0) == 0x04030201)
local Indexed = class {
    seen = ""
    function _get(key) {
        seen += key
        if (key == 3) throw "stop"
        return key
    }
}
local spy = Indexed()
why = null
try { little(spy, 1) } catch (e) { why = e }
assert(why == "stop" && spy.seen == "123")
assert(little(packet, 1) == 0xfffe8000)

function skipped(s, p) { return (s[p] << 16) | (s[p+1] << 8) | s[p+3] }
function mixed(s, t, p) { return (s[p] << 8) | t[p+1] }
function shifted(s, p) { return s[p] | (s[p+1] << 8) | (s[p+2] << 17) }
assert(skipped("abcd", 0) == 0x616264)
assert(mixed("abc", "xyz", 0) == 0x6179)
assert(shifted("abc", 0) == (0x6261 | (0x63 << 17)))
print("test_byte_load.nut passed\n")
