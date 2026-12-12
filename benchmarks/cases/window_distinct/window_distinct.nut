function window_distinct_kernel(n) {
    local window = array(1024, 0)
    local counts = array(2048, 0)
    local seed = 71
    local distinct = 0
    local sum = 0
    for (local i = 0; i < n; i++) {
        local slot = i & 1023
        if (i >= 1024) {
            local old = window[slot]
            counts[old]--
            if (counts[old] == 0) distinct--
        }
        seed = (seed * 25173 + 13849) & 65535
        local key = seed >> 5
        window[slot] = key
        if (counts[key] == 0) distinct++
        counts[key]++
        sum = (sum + distinct) & 0x3fffffff
    }
    return sum
}
