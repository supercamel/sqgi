#pragma once

BENCH_NOINLINE Int burst_gate(Int n) {
    Int samples[8] = {};
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        samples[i & 7] = (i & 16) ? ((total + i * 13) & 31) : 0;
        Int code = 23;
        for (Int k = 0; k < 8; ++k) {
            if (samples[k] > k + 8) code = (code * 17 + samples[k]) & 4095;
        }
        total = (total + code) & 0x3fffffff;
    }
    return total;
}
