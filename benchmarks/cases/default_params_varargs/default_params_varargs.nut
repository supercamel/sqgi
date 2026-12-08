function dp_clamp_scale(v, lo = 0, hi = 255, mult = 3) {
    if (v < lo) v = lo
    if (v > hi) v = hi
    return v * mult
}

function dp_var_mix(seed, ...) {
    local acc = seed
    local argc = vargv.len()
    for (local i = 0; i < argc; i++) {
        acc = (acc * 5 + vargv[i] + i) & 0x3fffffff
    }
    return acc
}

function default_params_varargs_kernel(n) {
    local total = 0
    for (local i = 0; i < n; i++) {
        local x = (i * 19) & 511
        local a = dp_clamp_scale(x)
        local b = dp_clamp_scale(x, 20)
        local c = dp_clamp_scale(x, 10, 120, 2)
        local d = dp_var_mix(i & 31, a & 63, b & 63)
        local e = dp_var_mix(d & 63, a & 31, b & 31, c & 31, i & 15)
        total = (total + a + b + c + d + e) & 0x3fffffff
    }
    return total
}
