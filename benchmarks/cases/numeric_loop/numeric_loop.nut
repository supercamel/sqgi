function numeric_loop_kernel(n) {
    local acc = 13
    for (local i = 0; i < n; i++) {
        acc = (acc + (i % 997) * 31 + (acc % 17) * 7 + 11) % 1000000007
    }
    return acc
}
