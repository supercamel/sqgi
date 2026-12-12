// A nested call allocates several short-lived instances and returns a scalar.
// Exercise the update result as well as the changed field.
class TickValue {
    value = 0.0
    constructor(v) { this.value = v }
    function offset(v) { return TickValue(this.value + v) }
}
class TickCounter {
    count = 0
    sum = 0.0
    function step(t) {
        if (t < 0.0) return -1.0
        local delta = TickValue(t).offset(0.5).offset(-0.25)
        local inc = (this.count += 3)
        this.count -= 2
        this.sum *= 0.5
        return (this.sum += delta.value) + (inc & 7)
    }
}
function scratch_ticks(n) {
    local counter = TickCounter(), total = 0.0
    for (local i = 0; i < n; ++i)
        total += counter.step((i & 7) * 0.25)
    return total + counter.count + counter.sum
}

// References in a cyclic graph, an array and a loop variable may all point
// to the same instance. Its identity and updates must survive reclamation.
class LinkSample {
    x = 0.0
    link = null
    constructor(x) { this.x = x }
    function sumUntil(first) {
        local total = 0.0, p = this
        while (p != first) { total += p.x; p = p.link }
        return total
    }
    function publish(v) {
        local next = LinkSample(v)
        next.link = this
        this.link = next
        return { parent = this, child = next }
    }
}
function keep_links(n) {
    local head = LinkSample(1.0), held = head, history = array(4, head)
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        local pair = head.publish((i & 31) * 0.125)
        if ((i & 63) == 0) held = pair.child
        history[i & 3] = pair.child
        local old = history[(i + 1) & 3]
        old.x += 0.25
        if (old == held) total += held.x
        total += pair.parent.link.x + old.x + held.x
    }
    return total + history[0].x + held.x
}

// An unbounded chain and a large array cannot be copied into bounded scratch.
// Keep growing the arena without altering earlier aliases.
function keep_chain(n) {
    local p = LinkSample(0.0), first = p
    for (local i = 0; i < n; ++i) {
        local next = LinkSample(i * 0.25)
        next.link = p
        p = next
    }
    return p.sumUntil(first)
}
function keep_many(n) {
    local first = LinkSample(1.0), history = array(300, first)
    for (local i = 0; i < n; ++i)
        history[i % 300] = LinkSample(i * 0.125)
    return history[0].x + history[128].x + history[299].x
}
function keep_previous(n) {
    local last = LinkSample(1.0), held = last, total = 0.0
    for (local i = 0; i < n; ++i) {
        if ((i & 127) == 0) held = last
        local next = LinkSample(i * 0.25)
        total += last.x + next.x + held.x
        last = next
    }
    return total
}
function optional_link(n) {
    local a = LinkSample(0.25)
    if (n >= 0) a.link = LinkSample(n * 0.5)
    return (a.link.x -= 1.5)
}

class OptionalReading {
    value = null
    backup = 1.5
    function adjusted() {
        if (null == this.backup) return -7.0
        return this.backup + 0.125
    }
}
function optional_reading(n) {
    local a = OptionalReading(), sum = 0.0
    for (local i = 0; i < n; ++i) {
        a.value = (i & 4) ? (i & 2) * 0.125 : null
        local saved = a.value
        sum += a.adjusted()
        a.backup = saved
        if (saved != null) sum += saved + 1.0
    }
    return sum + a.adjusted()
}
function checked_number(value, present) {
    local sample = OptionalReading()
    sample.value = present ? value : null
    if (sample.value == null) return -17.0
    return sample.value * 1.0
}
function required_number(n) {
    local a = OptionalReading()
    a.value = n < 0 ? null : n * 0.125
    return a.value + 1.0
}

// A fresh sequence starts from the same seed on every call. Inlining the
// inner loop must never write its loop-carried values back into that seed.
class ScaleReading {
    x = 0.0
    constructor(x) { this.x = x }
    function _mul(k) { return ScaleReading(this.x * k) }
}
class Readout {
    seed = null
    constructor() { this.seed = ScaleReading(4.0) }
    function series(x, gain = 0.5) {
        local current = this.seed
        for (local k = 0; k < 4; ++k)
            current = current * gain
        return sqrt(current.x) + (x > 2.0 ? 0.5 : 0.125) + this.seed.x
    }
}
class ReadingTotal {
    value = 0.0
    function add(x) { return (this.value += x) }
}
function series_total(n) {
    local readout = Readout(), sum = ReadingTotal(), total = 0.0
    for (local i = 0; i < n; ++i) {
        total += sum.add(readout.series((i & 7) * 0.5))
        total += readout.series(1.0, 0.25)
    }
    return total + readout.seed.x
}
class MovingReading {
    x = 0.0
    constructor(x) { this.x = x }
    function change() {
        local current = this
        for (local k = 0; k < 3; ++k) {
            current.x += 1.0
            current = MovingReading(current.x)
        }
        return current.x + this.x
    }
}
function changed_alias(n) {
    local reading = MovingReading(0.0), total = 0.0
    for (local i = 0; i < n; ++i) total += reading.change()
    return total + reading.x
}

// The same loop observes an empty array and then one or more elements.
// Its caller continues using the array and the loop counter after the call.
class Stream {
    function reduce(data, scale) {
        local total = 0.0
        foreach (sample in data) total += sample * scale
        return total
    }
    function shorten(alias, sample) {
        if (alias.len() > 2) alias.pop()
        return sample * 0.5
    }
    function drain(data, alias) {
        local total = 0.0
        foreach (sample in data) total += this.shorten(alias, sample)
        return total
    }
    function indexed(data) {
        local total = 0.0
        foreach (i, sample in data) total += i * sample
        return total
    }
}
function walk_values(n) {
    local data = [1.5], s = Stream(), total = 0.0
    data.pop()
    for (local i = 0; i < n; ++i) {
        total += s.reduce(data, (i & 3) * 0.5)
        if (data.len() < 8) data.append(i * 0.125)
        total += s.indexed(data)
    }
    return total + data.len()
}
function resize_alias(n) {
    local data = [1.0, 2.0, 3.0, 4.0], s = Stream(), total = 0.0
    for (local i = 0; i < n; ++i) {
        total += s.drain(data, data)
        data.append((i & 7) * 0.5)
    }
    return total + data.len()
}

// Exercise every promoted field register and an additional memory field.
// Two objects of the same type must keep their own independent values.
class WideSample {
    a = 1.0
    b = 2.0
    c = 3.0
    d = 4.0
    e = 5.0
    f = 6.0
    g = 7.0
    h = 8.0
    i = 9.0
    constructor(x) { this.h = x }
    function step(x) {
        if (x < 0.0) return -1.0
        this.a += x
        this.b += this.c
        this.d -= this.e
        this.f *= 0.5
        this.g += this.h
        this.h += 0.125
        this.i -= x
        return this.a + this.b + this.d + this.f + this.g + this.i
    }
}
function wide_fields(n) {
    local s = WideSample(17.0), total = 0.0
    for (local i = 0; i < n; ++i) total += s.step((i & 7) * 0.25)
    return total + s.h
}
function independent_fields(n) {
    local a = WideSample(0.25), b = WideSample(0.75), total = 0.0
    for (local i = 0; i < n; ++i) total += a.step(0.5) - b.step(0.75)
    return total + a.g - b.g
}

// Both policies require the argument copied into the private call frame.
// Their caller also keeps that value and a second accumulator across dispatch.
class ScaleUp {
    function calculate(x) { return x * 1.25 }
}
class ScaleDown {
    function calculate(x) {
        if (x > 1.5) return 2.0 - x * 0.25
        return x * 0.5
    }
}
class SwitchingSample {
    active = null
    offset = null
    bias = 0.25
    function evaluate(x) {
        local a = x * 0.25
        local y = this.active.calculate(a)
        if (this.offset == null) return this.bias + y - a
        return this.offset + y + a
    }
}
function switch_sample(n) {
    local s = SwitchingSample(), up = ScaleUp(), down = ScaleDown()
    local total = 0.0, other = 0.0
    for (local i = 0; i < n; ++i) {
        s.active = (i & 1) ? down : up
        if ((i & 3) == 0) s.offset = null
        else if ((i & 3) == 1) s.offset = 0.0
        else s.offset = 0.5
        local x = (i & 31) / 2.0
        total += s.evaluate(x)
        other += x * 0.125
    }
    return total + other
}
function missing_policy(n) {
    local s = SwitchingSample()
    if (n >= 0) s.active = ScaleUp()
    if (n == 1) s.offset = 1.0
    return s.evaluate(8.0)
}

// Finite literals can use a shorter comparison. Signed zero and two
// identical NaN payloads must still follow the VM's identity rule.
function compare_literal(value) {
    local sample = TickValue(value)
    local score = 0.0
    if (sample.value > 1.5) score += 1.0
    if (sample.value >= 1.5) score += 2.0
    if (sample.value < -2.5) score += 4.0
    if (sample.value <= -2.5) score += 8.0
    if (sample.value > 0.0) score += 16.0
    if (sample.value > -0.0) score += 32.0
    if (sample.value <= value) score += 64.0
    return score
}

// A failing indexed access inside a value-only walk must release all
// borrowed registers when control leaves the nested native frame.
class StreamLookup {
    function lookup(values, weights, k) {
        local total = 0.0
        foreach (x in values) total += x * weights[k]
        return total
    }
}
function checked_walk(n) {
    local s = StreamLookup(), data = [1.0, 2.0, 4.0], weights = [0.25, 0.5]
    local total = 0.0
    for (local i = 0; i < 3; ++i)
        total += s.lookup(data, weights, n < 0 ? 2 : (i & 1))
    return total
}

// Two classes share the same payload and tag layout. An absent value and
// a present zero compare differently to null but both are false in a branch.
class SecondReading {
    value = null
}
function alternating_readings(n) {
    local a = OptionalReading(), b = SecondReading(), score = 0.0
    for (local i = 0; i < n; ++i) {
        a.value = (i & 2) ? 0.0 : null
        b.value = (i & 4) ? 0.5 : null
        local sample = (i & 1) ? a : b
        if (sample.value != null) score += sample.value + 1.0
    }
    return score
}
function optional_truth(n) {
    local a = OptionalReading()
    if (n >= 0) a.value = n * 0.125
    if (a.value) return 1
    return 0
}
for (local i = 0; i < 4; ++i)
    if (optional_truth(-1) != 0 || optional_truth(0) != 0 || optional_truth(2) != 1)
        throw "nullable truth test"
