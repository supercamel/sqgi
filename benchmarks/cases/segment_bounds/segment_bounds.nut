// Accumulate the running span of each group of eight samples.
class SampleRange {
    low = 0.0
    high = 0.0
    function span(i) {
        local value = (((i * 137 + (i >> 3) * 53) & 1023) - 512) * 0.03125
        local lo = this.low, hi = this.high
        if ((i & 7) == 0) {
            lo = value
            hi = value
        }
        if (value < lo) lo = value
        if (value > hi) hi = value
        this.low = lo
        this.high = hi
        return hi - lo
    }
}
function sum_spans(state, n) {
    local total = 0.0
    for (local i = 0; i < n; ++i) total += state.span(i)
    return total
}
function segment_bounds_kernel(n) {
    local state = SampleRange()
    return sum_spans(state, n) + state.low * 2.0 + state.high
}
