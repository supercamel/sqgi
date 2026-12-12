#pragma once

inline Int score_cycle(Int count, Int period) {
    Int score = 0;
    for (Int i = 0; i < count; ++i) {
        const Int offset = (i - 17) % period;
        score = (score + offset * ((i & 7) + 1)) & 0x3fffffff;
    }
    return score;
}

BENCH_NOINLINE Int cycle_offsets(Int n) {
    Int first = n >> 1;
    return score_cycle(first, 128) + score_cycle(n - first, 131);
}
