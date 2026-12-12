function pointer_chase_kernel(n) {
    // Splice every index into one cycle, so no short cycle fits in a tiny cache.
    local links = array(32768, 0)
    local seed = 17
    for (local j = 1; j < links.len(); j++) {
        seed = (seed * 25173 + 13849) & 65535
        local k = seed % j
        links[j] = links[k]
        links[k] = j
    }
    local pos = 0
    local sum = 0
    for (local i = 0; i < n; i++) {
        for (local hop = 0; hop < 8; hop++) pos = links[pos]
        sum = (sum + pos) & 0x3fffffff
    }
    return sum
}
