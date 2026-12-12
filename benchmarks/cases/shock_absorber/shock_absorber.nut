// Update a damped reading with different gain for each direction and
// let the estimate decay in the central dead band.
function absorb_shock(level, reading) {
    if (reading < -7) return level * 0.625 + reading * 0.375
    if (reading > 11) return level * 0.75 + reading * 0.25
    return level * 0.875
}
function run_absorber(samples, n) {
    local width = samples.len(), level = 0.25, total = 0.0
    for (local i = 0; i < n; ++i) {
        level = absorb_shock(level, samples[i % width])
        total += level * level
    }
    return total + level
}
function shock_absorber_kernel(n) {
    local samples = []
    for (local i = 0; i < 256; ++i) samples.append(((i * 29 + (i >> 2)) & 63) - 32)
    return run_absorber(samples, n)
}
