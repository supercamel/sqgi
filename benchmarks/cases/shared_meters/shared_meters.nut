// Rewire the second port between batches. The first reading after both
// updates must include the second update when both ports share a meter.
class BatchMeter {
    value = 0
    constructor(seed) { this.value = seed }
    function push(x) { this.value = (this.value * 5 + x) & 65535 }
}
class MeterPort {
    meter = null
    constructor(meter) { this.meter = meter }
    function send(x) { this.meter.push(x) }
}

function poll_meters(a, b, n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        a.send(i & 31)
        b.send((i >> 3) & 7)
        total = (total + a.meter.value * 3 + b.meter.value) & 0x3fffffff
    }
    return total
}

function shared_meters_kernel(n) {
    local x = BatchMeter(7), y = BatchMeter(31)
    local a = MeterPort(x), b = MeterPort(y)
    local half = n >> 1
    local first = poll_meters(a, b, half)
    b.meter = x
    return (first + poll_meters(a, b, n - half) + x.value + 7 * y.value) & 0x3fffffff
}
