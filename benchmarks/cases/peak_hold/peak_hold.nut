// A replaced peak may still be the reference sample for the next window.
class PeakSample {
    level = 0.0
    tick = 0
    constructor(x, t) { this.level = x; this.tick = t }
    function valueAt(t) { return this.level - (t - this.tick) * 0.03125 }
}
class PeakTracker {
    peak = null
    constructor() { this.peak = PeakSample(0.0, 0) }
    function accept(x, t) {
        local sample = PeakSample(x, t)
        if (sample.level > this.peak.valueAt(t)) this.peak = sample
        return this.peak
    }
}
function peak_hold_kernel(n) {
    local tracker = PeakTracker(), held = tracker.peak, sum = 0.0
    for (local i = 0; i < n; ++i) {
        if ((i & 63) == 0) held = tracker.peak
        local sample = tracker.accept((((i * 53) ^ (i >> 3)) & 511) * 0.015625, i)
        sum += sample.valueAt(i) - held.valueAt(i) * 0.25
    }
    return sum + tracker.peak.level + held.tick * 0.125
}
