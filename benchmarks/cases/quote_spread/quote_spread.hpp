#pragma once

BENCH_NOINLINE double quote_spread(Int n) {
    struct Quote {
        double bid, ask;
        Quote merge(const Quote &other) const {
            double b = bid > other.bid ? bid : other.bid;
            double a = ask < other.ask ? ask : other.ask;
            return {b, a};
        }
    };
    double sum = 0.0;
    for (Int i = 0; i < n; ++i) {
        double x = ((i * 13) & 63) * 0.03125;
        double y = ((i * 47) & 127) * 0.015625;
        Quote first{x, x + 0.5}, second{y, y + 0.25};
        Quote best = first.merge(second);
        sum += best.ask - best.bid;
    }
    return sum;
}
