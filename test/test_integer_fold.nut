// Fold a byte string using a live lookup array and two caller-defined checks.
local errors = []
local fail = function(reason, n, digit) {
    errors.append([reason, n, digit])
    throw reason
}
local make = function(map) {
    return function(text, radix, limit, initial = 0) {
        local n = initial
        foreach (c in text) {
            local d = map[c]
            if (d < 0 || d >= radix) fail("digit", n, d)
            if (d > limit || n > (limit - d) / radix) fail("overflow", n, d)
            n = n * radix + d
        }
        return n
    }
}
local map = array(256, -1)
foreach (i, c in "0123456789ABCDEF") map[c] = i
local parse = make(map)
local alt = make(array(256, 1))
for (local i = 0; i < 100; ++i) {
    assert(parse("255", 10, 255) == 255)
    assert(parse("FF", 16, 255) == 255)
    assert(alt("FF", 10, 255) == 11)
    assert(parse("01", 2, 5, 1) == 5)
}
assert(parse("", 0, -1, 42) == 42)
assert(parse("0000", 1, 0) == 0)
assert(parse("2", 10, 32, -1) == -8)
local max = _intsize_ == 8 ? "9223372036854775807" : "2147483647"
local over = _intsize_ == 8 ? "9223372036854775808" : "2147483648"
assert(parse(max, 10, max.tointeger()) == max.tointeger())
assert(parse("0", max.tointeger(), max.tointeger(), 1) == max.tointeger())

// No partial accumulator updates, duplicated callbacks or changed error order.
local bad = function(text, radix, limit, why, prefix, digit) {
    local caught = null
    try { parse(text, radix, limit) } catch (e) { caught = e }
    assert(caught == why && errors.len() == 1)
    local entry = errors.pop()
    assert(entry[0] == why && entry[1] == prefix && entry[2] == digit)
}
bad(over, 10, max.tointeger(), "overflow", max.tointeger() / 10, 8)
bad("256", 10, 255, "overflow", 25, 6)
bad("259X", 10, 255, "overflow", 25, 9)
bad("25F", 10, 255, "digit", 25, 15)
bad("11?", 10, 255, "digit", 11, -1)
bad("5", 10, 4, "overflow", 0, 5)
bad("0", 0, 0, "digit", 0, 0)
bad("0", 2, -1, "overflow", 0, 0)

map[0] = 2
map[255] = 3
assert(parse(sqgi.bytes_from_array([255, 0, 255]), 4, 59) == 59)
map[49] = 2
assert(parse("11", 10, 255) == 22)
map[49] = 1.5
assert(parse("11", 10, 255) == 16.5)
map[49] = 1
map.resize(50)
local bounds = false
try { parse("12", 10, 255) } catch (_) { bounds = true }
assert(bounds && errors.len() == 0)
assert(parse("11", 10, 255) == 11)

// Near matches must keep the actual bytecode's comparisons and arithmetic.
function strict(text, radix, limit) {
    local n = 0
    foreach (c in text) {
        local d = map[c]
        if (d < 0 || d >= radix) throw "digit"
        if (d > limit || n >= (limit - d) / radix) return -1
        n = n * radix + d
    }
    return n
}
assert(strict("11", 10, 11) == -1)
local hooks = 0
setdebughook(function(kind, source, line, name) { hooks++ })
local result = parse("111", 10, 111)
setdebughook(null)
assert(hooks > 0 && result == 111)
print("test_integer_fold.nut passed\n")
