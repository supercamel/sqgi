function mixed_samples_kernel(n) {
    // Replace readings in a ring, sometimes receiving a fractional or missing value.
    local readings = array(64, 0)
    local sum = 0.0
    for (local i = 0; i < n; i++) {
        local raw = (i * 37 + 3) & 255
        local sample = raw
        if (raw < 13) sample = null
        else if (raw < 85) sample = raw * 0.125
        readings[i & 63] = sample
        local prev = readings[(i + 17) & 63]
        if (prev != null && sample != null) sum += (prev + sample) * 0.5
    }
    return sum
}
