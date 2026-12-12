function varint_delta_kernel(n) {
    // Read a repeating stream of signed ZigZag deltas of one to four bytes.
    local bytes = [2, 5, 128, 1, 145, 9, 0, 191, 203, 3, 64, 128, 128, 128, 1, 17]
    local pos = 0
    local value = 0
    local sum = 0
    for (local i = 0; i < n; i++) {
        local bits = 0
        local shift = 0
        while (true) {
            local b = bytes[pos++]
            bits = bits | ((b & 127) << shift)
            if (b < 128) break
            shift += 7
        }
        if (pos == bytes.len()) pos = 0
        local delta = (bits >> 1) ^ (-(bits & 1))
        value = (value + delta) & 0xffffff
        sum = (sum + value) & 0x3fffffff
    }
    return sum
}
