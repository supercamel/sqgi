function scalar_float_step(x, y) {
    return x * 0.5 + y
}

function float_call_kernel(n) {
    local value = 0.0
    for (local i = 0; i < n; i++) value = scalar_float_step(value, i % 7)
    return value
}
