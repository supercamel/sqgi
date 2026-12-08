function math_variable_kernel(n) {
    local total = 0.0
    for (local i = 0; i < n; i++) {
        local x = ((i % 97) + 1).tofloat() * 0.01
        total += sqrt(x) + sin(x) + cos(x) + log(x) + atan2(x, 0.75) + pow(x, 1.125)
    }
    return total
}
