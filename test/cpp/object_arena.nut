// A nested base call must operate on the derived receiver. The two policies
// give different updates even when they receive the same input.
class MeterBase {
    sum = 1.0
    function charge(x) {
        this.sum += x
        return this.sum
    }
}
class MeterScale extends MeterBase {
    factor = 0.25
    function charge(x) { return base.charge(x * this.factor) + this.factor }
}
class MeterOffset extends MeterBase {
    delta = -0.5
    function charge(x) { return base.charge(x + this.delta) - this.delta }
}
class MeterRack {
    meters = null
    constructor(a, b) { this.meters = [a, b, a] }
    function run(x) {
        local sum = 0.0
        foreach(k, m in this.meters) sum += m.charge(x + k)
        return sum
    }
}
function meter_total(n) {
    local rack = MeterRack(MeterScale(), MeterOffset()), total = 0.0
    for (local i=0; i<n; ++i) {
        total += rack.run((i & 7).tofloat() * 0.125)
    }
    return total + rack.meters[0].sum
}

// A null field can hold either sign of zero. A numeric use of null must
// leave the private frame and report the interpreter's original exception.
class OptionalReading {
    reading = null
    function copyFrom(other) {
        this.reading = other.reading
        if (this.reading == null) return -7.0
        return this.reading + 0.5
    }
}
function reading_total(n, x, bad) {
    local first = OptionalReading(), copy = OptionalReading(), sum = 1.0
    for (local i=0; i<n; ++i) {
        first.reading = (i & 1) ? x : null
        sum += copy.copyFrom(first)
    }
    if (bad) return sum + copy.reading
    return sum
}

// Old instances stay live even after moving to another allocation block.
class KeptPair {
    a = 0
    b = 0
    constructor(a,b) { this.a=a; this.b=b }
    function combine(other) { return this.a * 3 + other.b }
}
function pair_total(n) {
    local original = KeptPair(13, 17), prev = original, sum = 0
    for (local i=0; i<n; ++i) {
        local current = KeptPair(i+5, i+7)
        sum += current.combine(prev)
        prev = current
    }
    return sum + original.combine(prev)
}

// Compound assignments update both the stored value and the expression
// result. Read both across a call to a root function.
class SampleCounter {
    count = 0
    weight = 1.0
    function update(x) {
        local added = (this.count += x.tointeger())
        local scaled = (this.count *= -1)
        local removed = (this.count -= 3)
        this.weight *= -0.5
        this.weight -= x
        return added + 2 * scaled + 3 * removed + this.weight.tointeger()
    }
}
function apply_sample(counter, x) { return counter.update(x) }
function counter_total(n) {
    local counter = SampleCounter(), sum = 0
    for (local i=0; i<n; ++i) sum += apply_sample(counter, (i & 15) - 7.75)
    return sum + counter.count
}

foreach(n in [0, 1, 2, 7, 340, 341, 342, 1366, 4099]) {
    printf("VALUE %d %d %d\n", n, castf2i(meter_total(n)), pair_total(n))
    printf("VALUE %d %d\n", n, counter_total(n))
    foreach (x in [0.0, -0.0, -3.125]) {
        foreach (bad in [false, true]) {
            try {
                local y = reading_total(n, x, bad)
                printf("VALUE %d %d\n", n, castf2i(y))
            } catch (e) {
                printf("VALUE %d failed %s\n", n, e)
            }
        }
    }
}
