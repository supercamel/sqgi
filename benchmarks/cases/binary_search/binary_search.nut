function binary_search_kernel(n) {
    local arr = array(64, 0)
    for (local k = 0; k < 64; k++) arr[k] = k * 7 + (k >> 1)
    local total = 0
    for (local i = 0; i < n; i++) {
        for (local q = 0; q < 16; q++) {
            local target = ((i * 13 + q * 29) % 480)
            local lo = 0, hi = 63, found = -1
            while (lo <= hi) {
                local mid = (lo + hi) >> 1
                local v = arr[mid]
                if (v == target) { found = mid; break }
                else if (v < target) lo = mid + 1
                else hi = mid - 1
            }
            total += found + 1
        }
    }
    return total
}
