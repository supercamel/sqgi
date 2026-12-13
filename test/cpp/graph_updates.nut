// Selected reads must see the values written this trip, including fields
// kept in registers until loop exit.
class Readings {
    left = 1.0
    right = 2.0
    function sample(i) {
        this.left = this.left + 1.0
        this.right = this.right + 0.5
        return (i & 1) == 0 ? this.left : this.right
    }
}
function alternating_readings(pair, n) {
    local sum = 0.0
    for (local i = 0; i < n; ++i) sum += pair.sample(i)
    return sum
}
local pair = Readings()
foreach (n in [64, 17, 4099]) {
    local total = alternating_readings(pair, n)
    print(format("VALUE readings %.17g %.17g %.17g\n", total, pair.left, pair.right))
}

// A static replacement may change the default of an already locked class.
// Keep the earlier instance alive and check the value and type on new ones.
class PricedItem {
    price = 0
    fee = 0
    constructor(price) { this.price = price }
}
class Cashier {
    last = null
    function charge(i) {
        local item = PricedItem(i)
        this.last = item
        return item.price + item.fee
    }
}
function bill_items(cashier, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += cashier.charge(i)
    return total
}
local cashier = Cashier()
local original = PricedItem(-1)
cashier.last = original
local first = bill_items(cashier, 64)
PricedItem.newmember("fee", 1.5, null, true)
local second = bill_items(cashier, 16)
print(format("VALUE changed %.17g %.17g %s %d %.17g %d\n", first.tofloat(), second.tofloat(),
             typeof second, cashier.last.price, cashier.last.fee.tofloat(), original.fee))
PricedItem.newmember("fee", -2, null, true)
local third = bill_items(cashier, 32)
print(format("VALUE restored %d %s %d %d\n", third, typeof third, cashier.last.price, cashier.last.fee))

// A true boolean only proves the receiver is present when every path
// computed it with the same null check.
class ConditionalReader {
    next = null
    value = 7
    function read(mode) {
        local node = this.next
        local active = false
        if (mode == 0) active = true
        else active = (node != null)
        if (active) return node.value
        return 0
    }
}
function conditional_reads(root, mode, n) {
    local sum = 0
    for (local i = 0; i < n; ++i) sum += root.read(mode)
    return sum
}
local reader = ConditionalReader()
reader.next = ConditionalReader()
local warm = conditional_reads(reader, 1, 64)
reader.next = null
local failure = "none"
try { conditional_reads(reader, 0, 64) } catch (e) { failure = e }
local skipped = conditional_reads(reader, 1, 64)
reader.next = ConditionalReader()
reader.next.value = 11
local resumed = conditional_reads(reader, 0, 64)
print(format("VALUE joined %d %s %d %d\n", warm, failure, skipped, resumed))

// A check of the selected field or argument cannot prove that a different
// field or an earlier copy is safe to read after the paths merge.
class JoinReader {
    next = null
    other = null
    value = 13
    function read_field(mode) {
        local target = mode == 0 ? this.other : this.next
        if (target != null) return this.next.value
        return 1
    }
    function sample(node) {
        return node.value
    }
    function read_alias(mode) {
        local first = this.next
        local second = this.other
        local score = this.sample(mode == 0 ? second : first)
        return score + first.value
    }
}
function join_field(root, mode, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += root.read_field(mode)
    return total
}
function join_alias(root, mode, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += root.read_alias(mode)
    return total
}
function exercise_join(run) {
    local root = JoinReader()
    root.next = JoinReader()
    root.other = JoinReader()
    root.other.value = 9
    local warm = run(root, 1, 64)
    root.next = null
    local error = "none"
    try { run(root, 0, 64) } catch (e) { error = e }
    root.next = root.other
    local resumed = run(root, 0, 64)
    print(format("VALUE aliases %d %s %d\n", warm, error, resumed))
}
exercise_join(join_field)
exercise_join(join_alias)

// Keep the constant outside the signed 32-bit immediate range. Exercise
// both equality outcomes and a decremented local in the selected value.
class WideCounter {
    offset = 4294967296
    function sample(i) {
        local v = 4294967296 + (i & 3)
        if (v == 4294967296) return this.offset
        --v
        return v - this.offset
    }
}
function wide_values(counter, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += counter.sample(i)
    return total
}
print(format("VALUE wide %d\n", wide_values(WideCounter(), 4099)))

// Replace a newly created instance with a null field. Both branches join
// at a read of the same local, including when it was itself the receiver.
class Ticket {
    number = 0
    next = null
    constructor(i) { this.number = i }
    function issue(i) {
        local item = Ticket(i)
        if ((i & 3) == 1) item = this.next
        if ((i & 3) == 2) item = item.next
        return item == null ? 10 : item.number
    }
}
function issue_tickets(book, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += book.issue(i)
    return total
}
local book = Ticket(-1)
foreach (n in [64, 4099, 17])
    print(format("VALUE tickets %d %d\n", n, issue_tickets(book, n)))
