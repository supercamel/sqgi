#pragma once

BENCH_NOINLINE double interval_bins(Int n) {
    double total = 0.0;
    for (Int i = 0; i < n; ++i) {
        const double center = ((i * 67 & 2047) - 1024) * 0.03125;
        const double radius = std::sqrt(std::fabs(center) + 0.5);
        const double lo = std::floor(center - radius);
        const double hi = std::ceil(center + radius);
        total += (hi - lo) + lo * 0.125;
    }
    return total;
}
