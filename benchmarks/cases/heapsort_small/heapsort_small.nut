function heapsort_small_kernel(n) {
    local a = array(32, 0)
    local seed = 13579
    local total = 0
    for (local i = 0; i < n; i++) {
        for (local k = 0; k < 32; k++) {
            seed = (seed * 1103515245 + 12345) & 2147483647
            a[k] = seed % 10000
        }
        for (local start = 15; start >= 0; start--) {
            local root = start
            while (root * 2 + 1 < 32) {
                local child = root * 2 + 1
                if (child + 1 < 32 && a[child] < a[child + 1]) child++
                if (a[root] < a[child]) {
                    local tmp = a[root]
                    a[root] = a[child]
                    a[child] = tmp
                    root = child
                } else break
            }
        }
        for (local end = 31; end > 0; end--) {
            local tmp = a[end]
            a[end] = a[0]
            a[0] = tmp
            local root = 0
            while (root * 2 + 1 < end) {
                local child = root * 2 + 1
                if (child + 1 < end && a[child] < a[child + 1]) child++
                if (a[root] < a[child]) {
                    local t2 = a[root]
                    a[root] = a[child]
                    a[child] = t2
                    root = child
                } else break
            }
        }
        total += a[0] + a[15] * 3 + a[31] * 7
    }
    return total
}
