class Window {
    level = 1
    hits = 0
    function scale(x) { return (x << 2) ^ (x >>> 3) }
    function add(x) {
        this.hits++
        this.level = (this.level + this.scale(x)) & 65535
        return this.level
    }
}
class AlternateWindow extends Window {
    function add(x) { this.hits++; this.level = (this.level - x) & 65535; return this.level }
}
function sample(pool, i) {
    pool[i & 1].add(i)
    return pool[(i >> 1) & 1].add(1)
}
function rejected(pool, i) {
    // Keep a real exception handler in this callback. Array length alone
    // can now be compiled and would stop testing rejection and retry.
    try { return i == 0 ? pool.len() : -i }
    catch (err) { return 0 }
}
function fold(pool, fn, n) {
    local sum = 0
    for (local i = 0; i < n; i++) sum = (sum + fn(pool, i)) & 0x3fffffff
    return sum
}
function rotating(pool, n) {
    local sum = 0
    for (local i = 0; i < n; ++i) sum += pool[i % 2].add(i)
    return sum
}
pair <- [Window(), Window()]
alt <- AlternateWindow()

function run_windows() {
    local checksum = 0
    for (local k = 0; k < 4; ++k)
        checksum += fold(pair, rejected, 64)
    checksum += fold(pair, sample, 64)
    checksum += rotating(pair, 127)
    return checksum
}

// Distinct closures returned by the same factory share the closed total.
function makeRoutes() {
    local total = 3
    local make = function() {
        return function(x) {
            total = (total * 3 + x) & 65535
            return total
        }
    }
    return [make(), make()]
}
class Routes {
    handlers = null
    dispatches = 0
    constructor() { this.handlers = makeRoutes() }
    function emit(index, x) {
        local fn = this.handlers[index]
        return fn(x)
    }
}
function dispatch(bus, i) { return bus.emit(i & 1, i + 5) }
routes <- Routes()

// Both handlers share a prototype. A final indexed callback still has to
// retain the individual closure selected on the last trip.
function last_handler(bus, n) {
    local last = null
    for (local i = 0; i < n; ++i) {
        bus.dispatches++
        last = bus.handlers[i & 1]
        last(i)
    }
    return last
}

// The closure can also remain in a scratch slot after the call.
function sum_handlers(bus, n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        bus.dispatches++
        local fn = bus.handlers[i & 1]
        total += fn(i)
    }
    return total
}

function sweep(rows, n, width, offset) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local row = rows[(i * 5 + offset) % width]
        row.value += row.step
        total += row.value
    }
    return total
}

function mutable_width(rows, n, width) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local row = rows[i % width]
        row.value += row.step
        total += row.value
        width = 4 - width
    }
    return total
}

function tally(keys, totals, n, width) {
    local checksum = 0
    for (local i = 0; i < n; i++) {
        local key = keys[i % width]
        if (key in totals) totals[key] += 3
        else totals[key] <- 2
        checksum = (checksum + totals[key] * key.len()) & 65535
    }
    return checksum
}

rows <- [{value = 1, step = 3}, {step = 4, value = 2}, {step = 9, value = 5}]
keys <- ["cat", "dog", "cat", "fish"]
totals <- {}
function run_tables() {
    local checksum = sweep(rows, 87, 3, 7)
    checksum += mutable_width(rows, 79, 3)
    checksum += tally(keys, totals, 128, 4)
    checksum += tally(keys, totals, 127, 3)
    return checksum + rows[2].value + totals.cat + totals.dog + totals.fish
}

class Label {
    text = "!"
    serial = 0
    width = 0
    function measure() {
        local token = this.text + ":" + this.serial.tostring()
        this.width = token.len()
        return this.width + (this.text + this.serial).len()
    }
}

function measure_rows(items, n) {
    local width = 0
    for (local i = 0; i < n; ++i)
        width += items[i & 255].measure()
    return width
}

function escaped_labels(items, n) {
    local text = ""
    for (local i = 0; i < n; ++i) {
        local r = items[i & 255]
        r.width += 1
        text = r.text + r.serial.tostring()
    }
    return text
}

labels <- []
for (local k = 0; k < 256; ++k) labels.append(Label())
function run_labels() {
    local checksum = measure_rows(labels, 512)
    labels[20].serial = -100
    if (escaped_labels(labels, 277) != "!-100") throw "lost string contents"
    return checksum + labels[20].width
}

class LeafCounter {
    count = 0
    function inc(amount) { this.count += amount }
    function get(i) { return this.count + i }
}
class OtherCounter extends LeafCounter {
    function inc(amount) { this.count -= amount }
}
class CounterLink {
    child = null
    constructor(child) { this.child = child }
    function update(i) { this.child.inc(i) }
    function read(i) { return this.child.get(i) }
}

function drive_links(left, right, n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        left.update(i)
        right.update((i >> 1) & 7)
        total += left.child.count + right.child.count
    }
    return total
}

function sum_links(link, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += link.read(i)
    return total
}

function setup_links(link, n) {
    local total = 0
    for (local k = 0; k < 2; ++k) total += k
    for (local i = 0; i < n; ++i) total += link.read(i)
    return total
}

leftLink <- CounterLink(LeafCounter())
rightLink <- CounterLink(LeafCounter())
otherLeaf <- OtherCounter()

function run_links() {
    if (last_handler(routes, 64) != routes.handlers[1]) throw "lost odd handler"
    if (last_handler(routes, 65) != routes.handlers[0]) throw "lost even handler"
    local result = sum_handlers(routes, 64)
    if (routes.dispatches != 193) throw "wrong dispatch count"
    result += drive_links(leftLink, rightLink, 61)
    result += sum_links(leftLink, 67)
    result += setup_links(rightLink, 67)
    rightLink.child.count = 9
    result += setup_links(rightLink, 73)
    return result
}

class Token {
    value = 0
    next = null
    constructor(n) { this.value = n }
}

class Shuffler {
    first = null
    second = null
    pre = -1
    post = -1
    visits = 0
    duplicate = -1
    constructor() {
        this.first = Token(3)
        this.second = Token(11)
        this.first.next = this.second
    }
    function swap(i) {
        local before = (i == this.pre ? null : this.first)
        local value = before.value
        this.first = this.second
        this.second = before
        if (i == this.duplicate) this.second = this.first
        this.visits = this.visits + 1
        local after = (i == this.post ? null : this.first)
        return value * 2 + after.value
    }
}
function swap_tokens(pairing, n) {
    local sum = 0
    for (local i = 0; i < n; ++i) sum += pairing.swap(i)
    return sum
}
shuffler <- Shuffler()

// One mask is sufficient for both slots only while the pool has two items.
class MeterCell {
    level = 0.0
    function take(i) {
        this.level = this.level + i.tofloat() * 0.25
        return this.level
    }
}
meter_pool <- [MeterCell(), MeterCell()]
function read_meters(pool, n) {
    local sum = 0.0
    for (local i = 0; i < n; ++i) sum += pool[i & 1].take(i)
    return sum
}

// An unbounded index must retain the dynamic check. A side exit before
// the update can replay one trip. An error after the write cannot.
class Stream {
    samples = null
    visits = 0
    constructor() {
        this.samples = []
        for (local i = 0; i < 64; ++i) this.samples.append(i + 0.5)
    }
    function consume(i, early) {
        if (early > 0) this.visits = this.visits + 1
        local value = this.samples[i]
        if (early <= 0) this.visits = this.visits + 1
        return value
    }
}
data_stream <- Stream()
function read_samples(state, early, n) {
    local sum = 0.0
    for (local i = 0; i < n; ++i) sum += state.consume(i, early)
    return sum
}

class RateRule {
    lower = -3
    upper = 7
    low = 17
    high = -23
    function pick(x) {
        if (x <= this.lower) return this.low
        if (x >= this.upper) return this.high
        return x
    }
}
class RatePlan {
    rule = null
    bias = 6
    constructor(r) { this.rule = r }
    function apply(x) {
        local y = this.rule.pick(x)
        return y + this.bias
    }
}
function apply_rates(plan, n) {
    local sum = 0
    for (local i = 0; i < n; ++i)
        sum += plan.apply(((i * 13) & 31) - 16)
    return sum
}
ratePlan <- RatePlan(RateRule())
