#pragma once

BENCH_NOINLINE double segment_bounds(Int n) {
    struct SampleRange {
        double low = 0.0, high = 0.0;
        double span(Int i) {
            const double value = (((i * 137 + (i >> 3) * 53) & 1023) - 512) * 0.03125;
            double lo = low, hi = high;
            if ((i & 7) == 0) lo = hi = value;
            if (value < lo) lo = value;
            if (value > hi) hi = value;
            low = lo;
            high = hi;
            return hi - lo;
        }
    } state;
    double total = 0.0;
    for (Int i = 0; i < n; ++i) total += state.span(i);
    return total + state.low * 2.0 + state.high;
}
