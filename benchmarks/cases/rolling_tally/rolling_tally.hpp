#pragma once

BENCH_NOINLINE Int rolling_tally(Int n) {
    Int value = 13;
    auto credit = [&](Int x) { value += x; };
    auto charge = [&](Int x) {
        value = (value - x) & 65535;
        return value;
    };
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        credit((i * 7) & 31);
        if (i & 4) credit(3);
        total += charge((i * 11) & 31);
    }
    return total + value;
}
