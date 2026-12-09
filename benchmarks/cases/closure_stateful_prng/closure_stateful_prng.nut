function make_lcg_closure(seed) {
    local state = seed & 0x3fffffff
    return function() {
        state = (state * 48271 + 12345) & 0x3fffffff
        return state
    }
}

function make_accum_closure(init, step) {
    local acc = init
    return function(x) {
        acc = (acc + x * step) & 0x3fffffff
        return acc
    }
}

function closure_stateful_prng_kernel(n) {
    local r1 = make_lcg_closure(1337)
    local r2 = make_lcg_closure(424242)
    local acc = make_accum_closure(7, 3)
    local total = 0
    for (local i = 0; i < n; i++) {
        local a = r1()
        local b = r2()
        total = acc(((a ^ b) >> 8) & 1023)
    }
    return total
}
