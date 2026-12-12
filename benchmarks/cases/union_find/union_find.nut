function union_find_kernel(n) {
    // Process streams of edges on independent 256-node graphs.
    local parent = array(256, 0)
    local size = array(256, 0)
    local seed = 19
    local sum = 0
    for (local i = 0; i < n; i++) {
        if ((i & 511) == 0) {
            for (local j = 0; j < 256; j++) {
                parent[j] = j
                size[j] = 1
            }
        }
        seed = (seed * 25173 + 13849) & 65535
        local a = seed >> 8
        local b = seed & 255
        while (parent[a] != a) {
            parent[a] = parent[parent[a]]
            a = parent[a]
        }
        while (parent[b] != b) {
            parent[b] = parent[parent[b]]
            b = parent[b]
        }
        if (size[a] < size[b]) {
            local tmp = a
            a = b
            b = tmp
        }
        if (a != b) {
            parent[b] = a
            size[a] += size[b]
        }
        sum = (sum + a * 3 + size[a]) & 0x3fffffff
    }
    return sum
}
