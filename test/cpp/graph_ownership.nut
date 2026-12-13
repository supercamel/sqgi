// A reference read from a field or a table may be the last way to reach
// the old value after replacement. Exercise it after later allocations.
class Sample {
    value = 0
    constructor(n) { this.value = n }
}
class History {
    slots = null
    current = null
    writes = 0
    constructor() {
        this.slots = {}
        for (local k = -4; k < 4; ++k) this.slots[k] <- Sample(10 + k)
        this.current = Sample(5)
        this.slots[4294967297] <- Sample(43)
    }
    function exchange(i) {
        local key = (i & 7) - 4
        local fromTable = this.slots[key]
        local fromField = this.current
        this.slots[key] <- Sample(i + 1)
        this.current = null
        local removed = delete this.slots[key]
        local inserted = (this.slots[key] <- Sample(i + 2))
        this.current = Sample(i + 3)
        this.writes = this.writes + 1
        return fromField.value + fromTable.value + removed.value + inserted.value + this.slots[4294967297].value
    }
    function rotate(i) {
        local old = this.current
        local k = i & 3
        while (k > 0) {
            this.current = Sample(i + k)
            --k
        }
        return old.value
    }
}
function sum_history(h, n) {
    local sum = 0.25
    for (local i = 0; i < n; ++i) sum += h.exchange(i) * 0.5
    return sum
}
function rotate_history(h, n) {
    local sum = 0
    for (local i = 0; i < n; ++i) sum += h.rotate(i)
    return sum
}
local h = History()
foreach (n in [4099, 17, 4099]) {
    local total = sum_history(h, n)
    printf("VALUE history %.2f %d %d %d\n", total, h.writes, h.current.value, h.slots[-4].value)
}
local seen = h.current.weakref()
local check = sum_history(h, 32)
printf("VALUE weak %.2f %d %d\n", check, h.writes, seen.ref() == null ? 1 : 0)
local total = rotate_history(h, 4099)
printf("VALUE rotate %d %d\n", total, h.current.value)
