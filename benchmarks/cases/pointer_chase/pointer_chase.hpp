#pragma once

BENCH_NOINLINE Int pointer_chase(Int n) {
    std::vector<Int> links(32768, 0);
    Int seed = 17;
    for (Int j = 1; j < 32768; ++j) {
        seed = (seed * 25173 + 13849) & 65535;
        Int k = seed % j;
        links[j] = links[k];
        links[k] = j;
    }
    Int pos = 0, sum = 0;
    for (Int i = 0; i < n; ++i) {
        for (Int hop = 0; hop < 8; ++hop) pos = links[pos];
        sum = (sum + pos) & 0x3fffffff;
    }
    return sum;
}
