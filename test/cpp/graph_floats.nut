// Check the VM's numeric comparisons, including ordered and unordered
// operands. Report flags instead of formatting non-finite doubles.
class FloatProbe {
    x = 0.0
    y = 0.0
    function compare() {
        local x = this.x, y = this.y, mask = 0
        if (x > y) mask += 1
        if (x >= y) mask += 2
        if (x < y) mask += 4
        if (x <= y) mask += 8
        if (x == y) mask += 16
        if (x != y) mask += 32
        if (x) mask += 64
        if (!y) mask += 128
        if (x > 0) mask += 256
        if (x <= 3) mask += 512
        if (x != 0) mask += 1024
        if (x == 3.0) mask += 2048
        local higher = x > y, lower = x <= y
        if (higher) mask += 4096
        if (lower) mask += 8192
        if (1.0 / x < 0.0) mask += 16384
        return mask
    }
}

function probe_pairs(obj, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += obj.compare()
    return total
}
local zero = 0.0, nan = zero / zero, inf = 1.0 / zero, probe = FloatProbe()
foreach (pair in [[1.5, 2.5], [2.5, 1.5], [3.0, 3.0], [-zero, zero], [zero, -zero],
                  [nan, nan], [nan, -nan], [nan, zero], [zero, nan], [inf, -inf], [-inf, inf]]) {
    probe.x = pair[0]
    probe.y = pair[1]
    printf("VALUE flags %d\n", probe_pairs(probe, 128))
}

// The assignment after the mask can replace a safe index on one edge.
// On an error, the write before the access must be visible exactly once.
class IndexProbe {
    values = null
    visits = 0
    function sample(i, replacement) {
        local index = i & 3
        if (i == 37) index = replacement
        this.visits = this.visits + 1
        return this.values[index].tofloat() + this.values.len()
    }
}
function sum_samples(obj, replacement, n) {
    local total = 0.125
    for (local i = 0; i < n; ++i) total += obj.sample(i, replacement)
    return total
}
local indexed = IndexProbe()
foreach (data in [[1,2,3,4], [1,2.5,3,4], [1.5,2.5,3.5,4.5], [4,3,2,1]]) {
    indexed.values = data
    foreach (replacement in [3, -1, 4]) {
        indexed.visits = 0
        local got = 0.0, failed = false
        try { got = sum_samples(indexed, replacement, 128) } catch (err) { failed = true }
        if (failed != (replacement != 3) || indexed.visits != (failed ? 38 : 128))
            throw "array side exit lost or replayed an update"
        printf("VALUE samples %d %.17g\n", indexed.visits, got)
    }
}

// Keep more than fourteen doubles live across inlined calls. The last
// arguments and results have to survive a spill even on System V x86-64.
class FloatWindow {
    values = null
    function width() { return this.values.len() }
    function read(i) { return this.values[i & 3].tofloat() }
    function reduce(i) {
        local a = 0.5, b = 1.25, c = 2.5, d = 3.75
        local e = 4.0, f = 5.0, g = 6.0, h = 7.0
        local j = 8.0, k = 9.0, l = 10.0, m = 11.0
        local o = 12.0, p = 13.0, q = 14.0, r = 15.0
        local before = this.read(i), size = this.width()
        return (a + b + c + d + e + f + g + h + j + k + l + m + o + p + q + r + before) / size
    }
}
function sum_windows(window, n) {
    local total = 0.0
    for (local i = 0; i < n; ++i) total += window.reduce(i)
    return total
}
local window = FloatWindow()
foreach (data in [[2,4,6,8], [2,4,6,8,10], [2.0,4.0,6.0,8.0], [8,6,4,2]]) {
    window.values = data
    printf("VALUE window %.17g\n", sum_windows(window, 128))
}
