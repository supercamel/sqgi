// Many fields share a small number of temporary slots. The AArch64
// emitter must keep the entire field range out of D8-D15.
class Channels {
    a = 0.0
    b = 0.0
    c = 0.0
    d = 0.0
    e = 0.0
    f = 0.0
    g = 0.0
    h = 0.0
    function step() {
        this.a = this.a + 0.5
        this.b = this.b + 1.0
        this.c = this.c + 1.5
        this.d = this.d + 2.0
        this.e = this.e + 2.5
        this.f = this.f + 3.0
        this.g = this.g + 3.5
        this.h = this.h + 4.0
        return 1
    }
}
function advance_channels(channels, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += channels.step()
    return total
}
local channels = Channels()
if (advance_channels(channels, 257) != 257) throw "incorrect channel count"
foreach (x in [channels.a, channels.b, channels.c, channels.d,
               channels.e, channels.f, channels.g, channels.h])
    printf("VALUE channel %d\n", castf2i(x))

// Alternate writing and skipping a field. A skipped store must preserve
// the last value, even when the next invocation uses a different receiver.
class StepState {
    value = 0.0
    function advance(x) {
        if (x > 0.0) this.value = this.value + x
        return this.value
    }
}
function apply_steps(state, n, bias) {
    local total = 0.0
    for (local i = 0; i < n; ++i)
        total += state.advance((i & 3) * 0.5 + bias)
    return total
}
local a = StepState(), b = StepState()
a.value = -0.0
b.value = -3.25
foreach (bias in [-2.0, -0.75, 0.125, -2.0]) {
    foreach (obj in [a, b, a]) {
        local total = apply_steps(obj, 257, bias)
        printf("VALUE step %d %d %d\n", castf2i(total), castf2i(a.value), castf2i(b.value))
    }
}

// The negation must wrap for the minimum integer. Reads after two
// writes must see the second write when both names refer to one object.
class CounterPair {
    value = 0
    function put(x) { this.value = x }
}
function alternate_signs(left, right, n, delta) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        left.put(-delta)
        right.put(i % 17)
        total = total ^ left.value
    }
    return total
}
local u = CounterPair(), v = CounterPair()
foreach (delta in [7, 0x8000000000000000, -3, 0]) {
    foreach (obj in [v, u, v]) {
        local total = alternate_signs(u, obj, 257, delta)
        printf("VALUE sign %d %d %d\n", total, u.value, v.value)
    }
}
