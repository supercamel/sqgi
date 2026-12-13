class MixChannel {
    gain = 0.0
    previous = 0.0
    constructor(g) { this.gain = g }
    function sample(x) {
        local y = x * this.gain + this.previous * 0.25
        this.previous = x
        return y
    }
}

class MixBus {
    channels = null
    constructor() {
        this.channels = [MixChannel(0.5), MixChannel(1.25), MixChannel(0.75), MixChannel(-0.25)]
    }
    function mixPair(i, x) {
        local a = this.channels[i & 3].sample(x)
        local b = this.channels[(i >> 2) & 3].sample(x - 0.5)
        return a * 0.75 + b
    }
}

function channel_mix_kernel(n) {
    local bus = MixBus()
    local total = 0.0
    for (local i = 0; i < n; ++i)
        total += bus.mixPair(i, ((i * 13) & 63) - 32)
    return total
}
