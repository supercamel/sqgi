function array_append_kernel(n) {
    local values = []

    for (local i = 0; i < n; i++) {
        values.append(i % 251)
    }

    local sum = 0
    for (local i = 0; i < n; i++) {
        sum = (sum + values[i] * ((i % 7) + 1)) % 1000003
    }
    return sum + values.len() * 13
}
