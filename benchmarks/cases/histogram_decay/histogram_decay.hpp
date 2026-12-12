#pragma once

namespace histogram_decay_workload {
struct Bin {
    Int level = 0;
    Int feed(Int amount) { return level = (level * 15 + amount) >> 4; }
    Int decay() { return level -= level >> 3; }
};
using Bins = std::array<Bin, 8>;

inline Int sample_bins(Bins &bins, Int i) {
    Int after = bins[(i * 5) & 7].feed((i * 29) & 1023);
    return after - bins[(i >> 2) & 7].decay();
}

inline Int accumulate_bins(Bins &bins, Int (*sample)(Bins &, Int), Int n) {
    Int score = 0;
    for (Int i = 0; i < n; ++i)
        score = (score + sample(bins, i)) & 0x3fffffff;
    return score;
}
}

BENCH_NOINLINE Int histogram_decay(Int n) {
    using namespace histogram_decay_workload;
    Bins bins{};
    Int score = accumulate_bins(bins, sample_bins, n);
    for (const auto &bin : bins) score += bin.level;
    return score;
}
