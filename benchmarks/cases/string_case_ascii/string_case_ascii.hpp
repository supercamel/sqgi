#pragma once

BENCH_NOINLINE Int string_case_ascii(Int n) {
    static const std::string samples[4] = {
        "HelloWorld_JIT_2026",
        "SquirrelBytecodeLLVM",
        "MixedCase_String_Bench",
        "QuickBrownFox12345"
    };
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        const std::string &s = samples[i & 3];
        std::string lo(s.size(), '\0'), hi(s.size(), '\0');
        for (std::size_t k = 0; k < s.size(); ++k) {
            unsigned char c = static_cast<unsigned char>(s[k]);
            unsigned char lc = (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + 32) : c;
            lo[k] = static_cast<char>(lc);
            hi[k] = static_cast<char>((lc >= 'a' && lc <= 'z') ? (lc - 32) : lc);
        }
        std::size_t len = hi.size();
        total += static_cast<unsigned char>(lo[0]) + static_cast<unsigned char>(hi[0])
               + static_cast<unsigned char>(lo[len - 1]) + static_cast<unsigned char>(hi[len - 1])
               + (lo == hi ? 1 : 0);
    }
    return total;
}
