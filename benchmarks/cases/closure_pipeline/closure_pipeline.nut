function closure_pipeline_kernel(n) {
    local make_stage = function(bias) {
        local state = bias
        return function(v) {
            state = (state * 5 + v + bias) & 4095
            return state
        }
    }
    local stages = [make_stage(1), make_stage(3), make_stage(7), make_stage(9)]
    local sum = 0
    for (local i = 0; i < n; i++) {
        if ((i & 31) == 31) stages[(i >> 5) & 3] = make_stage(sum & 255)
        local v = i & 127
        foreach (stage in stages) v = stage(v)
        sum = (sum + v) & 0x3fffffff
    }
    return sum
}
