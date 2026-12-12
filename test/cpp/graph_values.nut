// A predicate can outlive its branch and be used again after other tests.
// Exercise both register operands and constants in the inlined method.
class Mixer {
    limit = 35
    amount = 0
    other = null
    function mix(i) {
        local small = i < 120
        local under = i <= this.limit
        local exact = i == this.limit
        local flip = !small
        local choose = true
        if (i > this.limit) choose = false
        local bits = (i & 3) + 1
        local mask = (i | 512) ^ 24576
        local x = ((mask << bits) | (i * 151)) ^ (i >> bits)
        x = ((x >>> bits) | 15) ^ 65
        x = x + ((-i >>> 4) & 127) + ((-i >>> bits) & 127)
        x = x + ((~i >> bits) & 127) + ((i << 2) & 15)
        if (under != choose) return -100
        if (exact) x = x + 1234567
        if (flip) x = -x
        if (this.other) x = x + this.other.limit
        this.amount = (x + this.amount) & 65535
        return small ? x : this.amount
    }
}

function sum_mix(box, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += box.mix(i)
    return total
}

local mixer = Mixer()
mixer.other = Mixer()
foreach (limit in [35, -13, 256]) {
    mixer.limit = limit
    local total = sum_mix(mixer, 257)
    printf("VALUE mix %d %d %d\n", limit, total, mixer.amount)
    mixer.other = mixer.other == null ? Mixer() : null
}

// Use an assignment result while replacing an existing mapping. The returned
// object and field still have to agree when the previous value loses an owner.
class Bucket {
    value = 0
    constructor(v) { this.value = v }
}
class Index {
    entries = null
    extra = null
    constructor() {
        this.entries = {}
        this.entries[0] <- Bucket(5)
        this.extra = Bucket(7)
    }
    function visit(i) {
        local key = i & 7
        local entries = this.entries
        local known = key in entries
        local hit = 0
        if (key in entries) hit = entries[key].value
        local item = (entries[key] <- Bucket(i + 37))
        local alias = (this.extra = item)
        local diff = (item.value = hit + i)
        local empty = (this.extra = null)
        if (null != empty) return -1
        if (known) return alias.value + diff
        return -diff
    }
}
function sum_index(index, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += index.visit(i)
    return total
}
local index = Index()
for (local k = 0; k < 2; ++k) {
    local total = sum_index(index, 1025)
    printf("VALUE index %d %d %d %d\n", k, total, index.entries[0].value, index.entries[7].value)
}

// A comparison made before a store describes the old link. Taking its
// true branch must not make the replacement link safe to dereference.
class Watch {
    current = null
    replacement = null
    visits = 0
    function visit(i) {
        local present = !(null == this.current)
        if (i == 43) this.current = this.replacement
        this.visits = this.visits + 1
        if (present) return this.current.value
        return -1
    }
}
function sum_watched(owner, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += owner.visit(i)
    return total
}
local watched = Watch()
watched.current = Bucket(11)
if (sum_watched(watched, 32) != 352) throw "wrong initial value"
watched.visits = 0
local message = "missing error"
try { sum_watched(watched, 128) } catch (e) { message = e }
if (watched.visits != 44 || message.find("value") == null) throw "lost field change"
printf("VALUE watched %d %s\n", watched.visits, message)

// Integer division can need VM error handling. A rejected callback at a
// shared header must not poison a subsequent supported callback.
function ratio(box, i) { return box.limit / (i + 1) }
function adjust(box, i) { return i > box.limit ? -i : i }
function combine(box, fn, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += fn(box, i)
    return total
}
mixer.limit = 7
local first = combine(mixer, ratio, 100)
local second = combine(mixer, adjust, 100)
printf("VALUE combine %d %d %d\n", first, second, combine(mixer, ratio, 100))

// The two sample roots have the same class but different table contents.
// The native path must handle a key wider than the immediate instructions,
// either receiver order, and a method call on a link that becomes null.
class Directory {
    entries = null
    item = null
    constructor() {
        this.entries = {}
        this.item = Mixer()
    }
    function read(i) {
        local key = 4294967313
        local offset = 8589934595
        local value = key in this.entries ? this.entries[key].value : 0
        return offset + value + this.item.mix(i)
    }
}
function visit_both(left, right, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += left.read(i) - right.read(i)
    return total
}
local a = Directory(), b = Directory()
a.entries[4294967313] <- Bucket(41)
a.entries[17] <- Bucket(9)
local forward = visit_both(a, b, 73)
local reverse = visit_both(b, a, 73)
if (forward != 2993 || reverse != -2993) throw "lost high key bits"
a.item = null
message = "missing error"
try { visit_both(a, b, 73) } catch (e) { message = e }
if (message.find("mix") == null) throw "missing method on null"
printf("VALUE directory %d %d %s\n", forward, reverse, message)
