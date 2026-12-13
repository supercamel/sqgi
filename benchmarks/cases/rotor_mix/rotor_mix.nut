// Mix two varying channels using a shared phase.
function rotor_mix_kernel(n) {
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        local angle = ((i * 53 & 4095) - 2048) * 0.001
        local left = (i & 31) * 0.125
        local right = (i & 15) * 0.25
        total += left * cos(angle) - right * sin(angle)
    }
    return total
}
