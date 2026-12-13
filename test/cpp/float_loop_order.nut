// Keep printing outside the hot loops so that the loop compiler sees
// both an inlined conditional return and a floating-point loop condition.
function choose_gt(x, y) { return x > y ? x : y }
function choose_le(x, y) { return x <= y ? x : y }
function select_pair(x, y, n) {
    local a = x, b = y
    for (local i = 0; i < n; ++i) {
        a = choose_gt(x, y)
        b = choose_le(x, y)
    }
    print("VALUE pair " + castf2i(a) + " " + castf2i(b) + "\n")
}

function count_steps(x, y) {
    local n = 0
    for (local v = x; v <= y; v += 1.0) ++n
    print("VALUE steps " + n + "\n")
}

local zero = 0.0, nan = casti2f(0x7ff8000000000000), inf = 1.0 / zero
local inputs = [-inf, -1.0, -zero, zero, 1.0, inf, nan, casti2f(0x7ff800000000abcd)]
foreach (x in inputs) foreach (y in inputs) select_pair(x, y, 128)
// Only finite bounds. An increment from -1.0 reaches positive zero.
foreach (x in [-1.0, -zero, zero, 1.0]) foreach (y in [-zero, zero, 1.0]) count_steps(x, y)

// Create NaNs separately from the selections. The VM can observe their
// sign through castf2i and through ordering against another NaN.
function invalid_div() { local z = 0.0; return z / z }
function invalid_sub() { local inf = 1.0 / 0.0; return inf - inf }
function invalid_mul() { local inf = 1.0 / 0.0; return 0.0 * inf }
function invalid_add() { local inf = 1.0 / 0.0; return -inf + inf }
function invalid_mix() { return (2.0 - 2.0) / (5.0 - 5.0) }
foreach (fn in [invalid_div, invalid_sub, invalid_mul, invalid_add, invalid_mix]) {
    for (local i = 0; i < 12; ++i) fn()
    print("VALUE invalid " + castf2i(fn()) + "\n")
}
