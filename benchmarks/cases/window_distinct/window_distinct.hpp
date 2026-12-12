#pragma once

BENCH_NOINLINE Int window_distinct(Int n) {
    std::array<Int, 1024> window{};
    std::array<Int, 2048> counts{};
    Int seed = 71, distinct = 0, sum = 0;
    for (Int i = 0; i < n; ++i) {
        Int slot = i & 1023;
        if (i >= 1024) {
            Int old = window[slot];
            counts[old]--;
            if (counts[old] == 0) distinct--;
        }
        seed = (seed * 25173 + 13849) & 65535;
        Int key = seed >> 5;
        window[slot] = key;
        if (counts[key] == 0) distinct++;
        counts[key]++;
        sum = (sum + distinct) & 0x3fffffff;
    }
    return sum;
}
