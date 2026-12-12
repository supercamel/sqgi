// Score two periodic sequences, each starting before its origin.
// The same loop receives a power-of-two and an odd period on each call.
function score_cycle(count, period) {
    local score = 0
    for (local i = 0; i < count; ++i) {
        local offset = (i - 17) % period
        score = (score + offset * ((i & 7) + 1)) & 0x3fffffff
    }
    return score
}
function cycle_offsets_kernel(n) {
    local first = n >> 1
    return score_cycle(first, 128) + score_cycle(n - first, 131)
}
