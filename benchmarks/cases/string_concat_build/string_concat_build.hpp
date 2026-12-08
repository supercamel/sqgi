#pragma once

BENCH_NOINLINE Int string_concat_build(Int n) {
    static const char *frags[8] = {"ab", "cde", "f12", "ghij", "k9", "lmno", "pq34", "rst"};
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        std::string s;
        for (int k = 0; k < 16; ++k) {
            s += frags[(i + k) & 7];
        }
        Int len = static_cast<Int>(s.size());
        total += len + static_cast<unsigned char>(s[0]) + static_cast<unsigned char>(s[len - 1]);
    }
    return total;
}
