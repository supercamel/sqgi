// Keep integer differences exact before the first floating-point operation.
// A double cannot distinguish the two large integer inputs below.
class MeterCell {
    value = 0
    prior = 0.0
    constructor(seed) { this.value = seed }
    function enter(x) {
        local delta = x - this.value
        this.prior = this.value
        this.value = x
        return delta * 0.5 + 0.25
    }
    function read() { return this.value }
}

function sample_cells(n, seed) {
    local a = MeterCell(seed), b = MeterCell(3)
    local cells = [a, b]
    local sum = 0.0
    for (local i = 0; i < n; ++i) {
        local x = cells[i & 1]
        local y = cells[(i >> 1) & 1]
        sum += x.enter(seed + 1)
        sum += y.enter(i + 0.5)
    }
    return sum + a.prior * 0.25 + b.value * 0.125
}

function numeric_fields(n, seed) {
    local m = MeterCell(seed)
    local sum = 0.0
    for (local i = 0; i < n; ++i) {
        if (i & 1) m.value = i * 0.25
        else m.value = seed + 1
        sum += (m.value - seed) * 0.5
    }
    return sum
}

function numeric_difference(n, seed) {
    local cells = [MeterCell(seed), MeterCell(0)]
    local sum = 0.0
    for (local i = 0; i < n; ++i) {
        local m = cells[i & 1]
        m.value = seed
        sum += m.enter(seed + 1)
        sum += m.enter(0.25) * 0.0
    }
    return sum
}

// These consumers need a real VM value. Replaying a branch, a mixed return,
// a bitwise operation or a null assignment must preserve the original type.
function branching_cell(n) {
    local m = MeterCell(0)
    local hits = 0
    for (local i = 0; i < n; ++i) {
        if (i & 1) m.value = 0
        else m.value = 0.5
        if (m.value) hits++
    }
    return hits
}
function returning_cell(n) {
    local m = MeterCell(1)
    for (local i = 0; i < n; ++i) {
        if (i & 1) m.value = i
        else m.value = 0.5
    }
    return m.read()
}
function bitwise_cell(n) {
    local m = MeterCell(0)
    local result = 0
    for (local i = 0; i < n; ++i) {
        m.value = i
        if (i == 1401) m.value = 0.5
        result += m.value & 7
    }
    return result
}
function nullable_cell(n) {
    local m = MeterCell(0)
    for (local i = 0; i < n; ++i) {
        m.value = i
        if (i & 1) m.value = 0.5
        if (i == 1401) m.value = null
    }
    return m.value
}

foreach (seed in [9007199254740992, -3, 11, -9007199254740992]) {
    foreach (n in [1, 2, 1537, 4098, 1402]) {
        local x = sample_cells(n, seed)
        local y = numeric_fields(n, seed)
        local z = numeric_difference(n, seed)
        assert(z == n * 0.75)
        assert(branching_cell(n) == (n + 1) / 2)
        local a = returning_cell(n)
        local b = null
        try { b = bitwise_cell(n) }
        catch (e) { b = "caught" }
        local c = nullable_cell(n)
        printf("VALUE %d %d %d %d %d %s %s %s %s\n", n, seed, castf2i(x), castf2i(y),
               castf2i(z), typeof a, a.tostring(), b.tostring(), c == null ? "null" : c.tostring())
    }
}
