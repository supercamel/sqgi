#pragma once

BENCH_NOINLINE double peak_hold(Int n) {
    struct Sample {
        double level;
        Int tick;
        double value_at(Int t) const { return level - (t - tick) * 0.03125; }
    };
    struct Tracker {
        Sample peak{0.0, 0};
        Sample accept(double x, Int t) {
            Sample sample{x, t};
            if (sample.level > peak.value_at(t)) peak = sample;
            return peak;
        }
    } tracker;
    Sample held = tracker.peak;
    double sum = 0.0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 63) == 0) held = tracker.peak;
        Sample sample = tracker.accept((((i * 53) ^ (i >> 3)) & 511) * 0.015625, i);
        sum += sample.value_at(i) - held.value_at(i) * 0.25;
    }
    return sum + tracker.peak.level + held.tick * 0.125;
}
