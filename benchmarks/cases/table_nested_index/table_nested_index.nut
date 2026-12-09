function table_nested_index_kernel(n) {
    local keys = ["red", "green", "blue", "gold", "cyan", "lime", "pink", "gray"]
    local index = {}
    foreach (ki, k in keys) {
        local bucket = []
        for (local j = 0; j < 6; j++) {
            bucket.append((ki * 13 + j * 7 + 1) & 127)
        }
        index[k] <- bucket
    }
    local total = 0
    for (local i = 0; i < n; i++) {
        local k = keys[(i * 3 + 1) & 7]
        local b = index[k]
        local s = 0
        foreach (v in b) s = s + v
        b[i % 6] = (b[i % 6] + (i & 15)) & 255
        total = (total + s) & 0x3fffffff
    }
    return total
}
