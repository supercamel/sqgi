function make_integrator(seed, weight) {
    local state = seed
    return function(sample) {
        state = (state * weight + sample) & 65535
        return state
    }
}

function dual_integrator_kernel(n) {
    local left = make_integrator(13, 3)
    local right = make_integrator(91, 5)
    local total = 0
    for (local i = 0; i < n; ++i) {
        local update = (i & 4) == 0 ? left : right
        total += update(i & 255)
    }
    return total + left(0) - right(0)
}
