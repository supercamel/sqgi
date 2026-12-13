#pragma once

BENCH_NOINLINE Int window_match(Int n) {
    Int start = 209, total = 0;
    for (Int i = 0; i < n; ++i) {
        const Int tick = ((i * 71 + 17) ^ (i >> 5)) & 255;
        const Int stop = (start + 45) & 255;
        const bool inside = (tick >= start && tick < stop) ||
                            (stop < start && (tick >= start || tick < stop));
        if (inside) total = (total + tick + 1) & 0x3fffffff;
        start = (start + (inside ? 13 : 3)) & 255;
    }
    return total + start;
}
