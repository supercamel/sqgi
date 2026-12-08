function array_float_kernel(n) {
    local a = [0.5, 1.5, 2.5, 3.5]
    local sum = 0.0
    for (local i = 0; i < n; i++) sum += a[i % 4]
    return sum
}
