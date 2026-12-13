function burst_gate_kernel(n) {
    local samples = array(8, 0)
    local keep = function(index, value) { return value > index + 8 }
    local combine = function(acc, value) { return (acc * 17 + value) & 4095 }
    local total = 0
    for (local i = 0; i < n; ++i) {
        local level = (i & 16) ? ((total + i * 13) & 31) : 0
        samples[i & 7] = level
        local active = samples.filter(keep)
        local code = active.reduce(combine, 23)
        total = (total + code) & 0x3fffffff
    }
    return total
}
