function array_read_kernel(n) {
    local a = [1, 2, 3, 4]
    local sum = 0
    for (local i = 0; i < n; i++) sum += a[i % 4]
    return sum
}
