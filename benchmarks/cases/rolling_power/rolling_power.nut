// Maintain the sum of squares over a moving window of signed samples.
function rolling_power_kernel(n) {
    local ring = array(128, 0.0)
    local power = 0.0, total = 0.0
    for (local i = 0; i < n; ++i) {
        local k = i & 127
        local sample = ((((i * 71) ^ (i >> 4)) & 511) - 256) * 0.015625
        power -= ring[k]
        ring[k] = sample * sample
        power += ring[k]
        total += power * ((i & 3) + 1)
    }
    return total + power
}
