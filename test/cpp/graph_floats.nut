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

// Compare raw results for both destination choices. Numeric equality
// would hide a swapped zero and cannot distinguish two NaN payloads.
class FloatSelection {
    x = 0.0
    y = 0.0
    a = 0.0
    b = 0.0
    c = 0.0
    d = 0.0
    e = 0.0
    f = 0.0
    g = 0.0
    h = 0.0
    magnitude = 0.0
    lt = 0.0
    le = 0.0
    gt = 0.0
    ge = 0.0
    function update() {
        local x = this.x, y = this.y
        local a = x, b = x, c = x, d = x, e = y, f = y, g = y, h = y
        if (a < y) a = y
        if (b <= y) b = y
        if (c > y) c = y
        if (d >= y) d = y
        if (x < e) e = x
        if (x <= f) f = x
        if (x > g) g = x
        if (x >= h) h = x
        // Distinct literal bit patterns exercise both choices, including
        // the sign on a zero result and unequal NaN payloads as inputs.
        this.lt = x < y ? -0.25 : 0.375
        this.le = x <= y ? 8.0 : 0.0
        this.gt = x > y ? 0.0 : -2.75
        this.ge = x >= y ? -0.0 : 0.125
        if (x < 0.0) x = -x
        this.a = a
        this.b = b
        this.c = c
        this.d = d
        this.e = e
        this.f = f
        this.g = g
        this.h = h
        this.magnitude = x
        return 1
    }
}
function run_selections(items, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += items[i & 63].update()
    return total
}
local selections = []
local inputs = [-inf, -1.0, -zero, zero, 1.0, inf, nan, casti2f(0x7ff800000000abcd)]
foreach (x in inputs) foreach (y in inputs) {
    local selected = FloatSelection()
    selected.x = x
    selected.y = y
    selections.append(selected)
}
// Cross the backedge repeatedly so a native run visits every pair.
if (run_selections(selections, 512) != 512) throw "selection count"
foreach (selected in selections) {
    local row = "VALUE selections"
    foreach (v in [selected.a, selected.b, selected.c, selected.d, selected.e,
                   selected.f, selected.g, selected.h, selected.magnitude,
                   selected.lt, selected.le, selected.gt, selected.ge])
        row += " " + castf2i(v)
    print(row + "\n")
}
