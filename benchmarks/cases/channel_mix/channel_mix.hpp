#pragma once

BENCH_NOINLINE double channel_mix(Int n) {
    struct Channel {
        double gain, previous;
        double sample(double x) {
            const double y = x * gain + previous * 0.25;
            previous = x;
            return y;
        }
    };
    struct Bus {
        Channel channels[4] = {{0.5, 0}, {1.25, 0}, {0.75, 0}, {-0.25, 0}};
        double mixPair(Int i, double x) {
            const double a = channels[i & 3].sample(x);
            const double b = channels[(i >> 2) & 3].sample(x - 0.5);
            return a * 0.75 + b;
        }
    } bus;
    double total = 0.0;
    for (Int i = 0; i < n; ++i) total += bus.mixPair(i, ((i * 13) & 63) - 32);
    return total;
}
