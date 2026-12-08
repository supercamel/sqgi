function dynamic_key_get_set_kernel(n) {
    local keys = ["a", "b", "c", "d"]
    local state = { a = 1, b = 2, c = 3, d = 4 }
    local acc = 0

    for (local i = 0; i < n; i++) {
        local key = keys[i % 4]
        local next_key = keys[(i + 1) % 4]
        local current = state[key]
        local next_value = (current + i * 3 + 7) % 1000003
        state[key] = next_value
        acc = (acc + state[next_key] + next_value) % 1000003
    }

    return acc + state.a * 3 + state.b * 5 + state.c * 7 + state.d * 11
}
