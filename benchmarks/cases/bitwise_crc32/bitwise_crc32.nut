function bitwise_crc32_kernel(n) {
    local state = 2463534242
    local total = 0
    for (local i = 0; i < n; i++) {
        local crc = 4294967295
        for (local b = 0; b < 8; b++) {
            state = (state ^ ((state << 13) & 4294967295)) & 4294967295
            state = (state ^ (state >>> 17)) & 4294967295
            state = (state ^ ((state << 5) & 4294967295)) & 4294967295
            crc = (crc ^ (state & 255)) & 4294967295
            for (local bit = 0; bit < 8; bit++) {
                if ((crc & 1) != 0) crc = ((crc >>> 1) ^ 3988292384) & 4294967295
                else crc = crc >>> 1
            }
        }
        crc = (crc ^ 4294967295) & 4294967295
        total += crc & 65535
    }
    return total
}
