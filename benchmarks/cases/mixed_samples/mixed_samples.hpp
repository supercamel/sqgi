#pragma once

BENCH_NOINLINE double mixed_samples(Int n) {
    struct Reading { double value; bool missing; };
    std::array<Reading, 64> readings{};
    double sum = 0;
    for (Int i = 0; i < n; ++i) {
        Int raw = (i * 37 + 3) & 255;
        Reading sample{double(raw), false};
        if (raw < 13) sample.missing = true;
        else if (raw < 85) sample.value = raw * 0.125;
        readings[i & 63] = sample;
        Reading prev = readings[(i + 17) & 63];
        if (!prev.missing && !sample.missing) sum += (prev.value + sample.value) * 0.5;
    }
    return sum;
}
