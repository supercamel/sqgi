#pragma once

BENCH_NOINLINE Int string_rle_encode(Int n) {
    static const std::string inputs[4] = {
        "aaabbbbbccdddddeeeffggggg",
        "zzzzzyyyyxxxwwvvuuuuutttt",
        "aabbaabbaabbaabbaabb",
        "mmmmmmmnnnnnnnnooooooo"
    };
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        const std::string &s = inputs[i & 3];
        const std::size_t len = s.size();
        std::string out;
        std::size_t k = 0;
        while (k < len) {
            char ch = s[k];
            std::size_t run = 1;
            while (k + run < len && s[k + run] == ch) ++run;
            out.push_back(ch);
            out += std::to_string(run);
            k += run;
        }
        total += static_cast<Int>(out.size()) * 7
               + static_cast<unsigned char>(out[0]) + static_cast<unsigned char>(out.back());
    }
    return total;
}
