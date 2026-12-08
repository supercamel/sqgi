function lz77_compress_kernel(n) {
    local samples = [
        "abracadabra_abracadabra_cadabra!",
        "the_quick_brown_fox_the_quick_fox",
        "aaaaabbbbbcccccdddddaaaaabbbbbcc",
        "sqgi_llvm_jit_sqgi_llvm_fast_jit"
    ]
    local total = 0
    for (local i = 0; i < n; i++) {
        local s = samples[i & 3]
        local len = s.len()
        local pos = 0
        local tokens = 0
        local acc = 0
        while (pos < len) {
            local best_len = 0
            local best_dist = 0
            local wstart = pos > 16 ? pos - 16 : 0
            for (local j = wstart; j < pos; j++) {
                local mlen = 0
                while (pos + mlen < len && mlen < 12 && s[j + mlen] == s[pos + mlen]) {
                    mlen++
                }
                if (mlen > best_len) {
                    best_len = mlen
                    best_dist = pos - j
                }
            }
            if (best_len >= 3) {
                acc += best_dist * 17 + best_len * 31
                pos += best_len
            } else {
                acc += s[pos]
                pos++
            }
            tokens++
        }
        total += acc + tokens * 7
    }
    return total
}
