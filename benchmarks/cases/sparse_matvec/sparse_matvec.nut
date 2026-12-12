function sparse_matvec_kernel(n) {
    // One compressed sparse row per iteration. Rotate the input after each sweep.
    local offsets = [0]
    local cols = []
    local weights = []
    local x = []
    for (local j = 0; j < 2048; j++) x.append(((j * 47) & 255) * 0.0625)
    for (local r = 0; r < 512; r++) {
        for (local k = 0; k <= (r & 15); k++) {
            cols.append((r * 61 + k * 307) & 2047)
            weights.append((((r + k * 11) & 31) - 15) * 0.125)
        }
        offsets.append(cols.len())
    }
    local sum = 0.0
    for (local i = 0; i < n; i++) {
        local r = i & 511
        local shift = i >> 9
        local dot = 0.0
        for (local k = offsets[r]; k < offsets[r + 1]; k++) {
            dot += weights[k] * x[(cols[k] + shift) & 2047]
        }
        sum += dot
    }
    return sum
}
