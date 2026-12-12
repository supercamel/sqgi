#pragma once

namespace envelope_workload {
struct Envelope {
    double level = 0.0;
    double sample(double x) {
        if (x < 0.0) x = -x;
        double rate = x > level ? 0.5 : 0.0625;
        level += (x - level) * rate;
        return level;
    }
};

struct Bank {
    std::array<Envelope, 16> channels{};
    std::array<double, 16> gains{};
    Bank() {
        for (Int k = 0; k < 16; ++k) gains[k] = 0.25 + (k & 7) * 0.0625;
    }
    double frame(Int i) {
        double peak = 0.0;
        for (Int j = 0; j < 3; ++j) {
            Int k = (i + j * 5) & 15;
            double x = (((i * 97 + j * 29) & 1023) - 512) * 0.001953125;
            double y = channels[k].sample(x) * gains[k];
            if (y > peak) peak = y;
        }
        return peak;
    }
};
}

BENCH_NOINLINE double envelope_bank(Int n) {
    envelope_workload::Bank bank;
    double total = 0.0;
    for (Int i = 0; i < n; ++i) total += bank.frame(i);
    for (Int k = 0; k < 16; ++k) total += (k + 1) * bank.channels[k].level;
    return total;
}
