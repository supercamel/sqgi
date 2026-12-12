// A removable channel retains its filter state while disconnected.
class SensorFilter {
    gain = 0.0
    average = 0.0
    deviation = 0.0
    constructor(gain) { this.gain = gain }
    function observe(x) {
        local delta = x - this.average
        this.average += delta * this.gain
        this.deviation += (fabs(delta) - this.deviation) * 0.125
        return this.average + this.deviation * 0.5
    }
}

class SensorRack {
    channels = null
    constructor() { this.channels = [SensorFilter(0.125), SensorFilter(0.25), SensorFilter(0.5)] }
    function scanChannels(x) {
        local total = 0.0
        foreach (filter in this.channels) total += filter.observe(x)
        return total / this.channels.len()
    }
}

function sensor_bank_kernel(n) {
    local rack = SensorRack()
    local extra = SensorFilter(0.0625)
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        if ((i & 255) == 128) rack.channels.append(extra)
        if ((i & 255) == 255) rack.channels.pop()
        total += rack.scanChannels((i * 17 & 255) * 0.03125)
    }
    return total
}
