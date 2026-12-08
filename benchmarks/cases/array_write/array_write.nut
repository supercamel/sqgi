function array_write_kernel(n) {
    local values = [0, 0, 0, 0, 0, 0, 0, 0]

    for (local i = 0; i < n; i++) {
        local slot = i % 8
        values[slot] = (values[slot] + i * 5 + slot) % 1000003
    }

    local sum = 0
    for (local i = 0; i < 8; i++) {
        sum = (sum + values[i] * (i + 3)) % 1000003
    }
    return sum
}
