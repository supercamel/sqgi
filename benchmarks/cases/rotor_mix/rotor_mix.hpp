#pragma once

BENCH_NOINLINE double rotor_mix(Int n) {
    double total = 0.0;
    for (Int i = 0; i < n; ++i) {
        const double angle = ((i * 53 & 4095) - 2048) * 0.001;
        const double left = (i & 31) * 0.125;
        const double right = (i & 15) * 0.25;
        total += left * std::cos(angle) - right * std::sin(angle);
    }
    return total;
}
