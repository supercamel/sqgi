// Two stages share a gain and a scrambler, applied in opposite orders.
class SignalGain {
    factor = 0
    constructor(factor) { this.factor = factor }
    function apply(x) { return (x * this.factor) & 65535 }
}
class SignalFold {
    mask = 0
    constructor(mask) { this.mask = mask }
    function apply(x) { return x ^ (x >> 5) ^ this.mask }
}
class SignalStage {
    first = null
    second = null
    constructor(a, b) { this.first = a; this.second = b }
    function process(x) { return this.second.apply(this.first.apply(x)) }
}

function mix_signals(a, b, n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local sample = (i * 31) & 65535
        total = (total + (a.process(sample) ^ b.process(sample))) & 0x3fffffff
    }
    return total
}

function signal_path_kernel(n) {
    local gain = SignalGain(13), fold = SignalFold(217)
    return mix_signals(SignalStage(gain, fold), SignalStage(fold, gain), n)
}
