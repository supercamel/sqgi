#pragma once

namespace bin_transfer_workload {
struct Bin { Int stock; };
using Bins = std::array<Bin *, 16>;

inline Int transfer_units(Bins &bins, Int n) {
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        auto &a = *bins[i & 15], &b = *bins[(i >> 2) & 15];
        Int units = (a.stock >> 3) & 7;
        a.stock -= units;
        b.stock += units;
        total = (total + a.stock * 7 + b.stock) & 0x3fffffff;
    }
    return total;
}
}

BENCH_NOINLINE Int bin_transfer(Int n) {
    using namespace bin_transfer_workload;
    std::array<Bin, 16> storage{};
    Bins bins{};
    for (Int k = 0; k < 16; ++k) {
        storage[k].stock = k * 13 + 41;
        bins[k] = &storage[k];
    }
    bins[13] = bins[2];
    Int score = transfer_units(bins, n);
    for (Int k = 0; k < 16; ++k) score += (k + 1) * bins[k]->stock;
    return score;
}
