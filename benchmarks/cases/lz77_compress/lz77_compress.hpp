inline Int lz77_compress(Int n) {
    static const std::string samples[4] = {
        "abracadabra_abracadabra_cadabra!",
        "the_quick_brown_fox_the_quick_fox",
        "aaaaabbbbbcccccdddddaaaaabbbbbcc",
        "sqgi_llvm_jit_sqgi_llvm_fast_jit"
    };
    Int total = 0;
    for (Int i = 0; i < n; i++) {
        const std::string &s = samples[i & 3];
        Int len = static_cast<Int>(s.size());
        Int pos = 0, tokens = 0, acc = 0;
        while (pos < len) {
            Int best_len = 0, best_dist = 0;
            Int wstart = pos > 16 ? pos - 16 : 0;
            for (Int j = wstart; j < pos; j++) {
                Int mlen = 0;
                while (pos + mlen < len && mlen < 12 && s[j + mlen] == s[pos + mlen]) mlen++;
                if (mlen > best_len) { best_len = mlen; best_dist = pos - j; }
            }
            if (best_len >= 3) {
                acc += best_dist * 17 + best_len * 31;
                pos += best_len;
            } else {
                acc += static_cast<unsigned char>(s[pos]);
                pos++;
            }
            tokens++;
        }
        total += acc + tokens * 7;
    }
    return total;
}
