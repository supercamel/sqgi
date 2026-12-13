#pragma once

BENCH_NOINLINE double rolling_power(Int n) {
    double ring[128] = {};
    double power = 0.0, total = 0.0;
    for (Int i = 0; i < n; ++i) {
        const Int k = i & 127;
        const double sample = ((((i * 71) ^ (i >> 4)) & 511) - 256) * 0.015625;
        power -= ring[k];
        ring[k] = sample * sample;
        power += ring[k];
        total += power * ((i & 3) + 1);
    }
    return total + power;
}
