function gen_filtered_seq(seed, count) {
    local x = seed & 1023
    for (local k = 0; k < count; k++) {
        x = (x * 13 + 7) & 1023
        if ((x & 1) == 0) {
            yield (x >> 1) + k
        } else {
            yield x * 3 + 1
        }
    }
}

function generator_stream_kernel(n) {
    local total = 0
    for (local i = 0; i < n; i++) {
        local acc = 0
        foreach (v in gen_filtered_seq(i * 5 + 3, 8)) {
            acc = (acc + v) & 0x3fffffff
        }
        total = (total + acc) & 0x3fffffff
    }
    return total
}
