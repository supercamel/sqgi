#pragma once

inline double absorb_shock(double level, Int reading) {
    if (reading < -7) return level * 0.625 + reading * 0.375;
    if (reading > 11) return level * 0.75 + reading * 0.25;
    return level * 0.875;
}

BENCH_NOINLINE double shock_absorber(Int n) {
    std::array<Int, 256> samples{};
    for (Int i = 0; i < 256; ++i) samples[i] = ((i * 29 + (i >> 2)) & 63) - 32;
    double level = 0.25, total = 0.0;
    for (Int i = 0; i < n; ++i) {
        level = absorb_shock(level, samples[i % samples.size()]);
        total += level * level;
    }
    return total + level;
}
