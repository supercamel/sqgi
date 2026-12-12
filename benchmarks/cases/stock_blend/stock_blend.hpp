#pragma once

namespace stock_workload {
struct Line {
    Int units;
    double cost;
    void receive(Int count, double price) {
        double value = cost * units + price * count;
        units += count;
        cost = value / units;
    }
    double sell(Int count, double price) {
        if (units < count) receive(count + 9, price);
        units -= count;
        return cost * count;
    }
};

inline double value_sales(const std::array<Line *, 32> &lines, Int n) {
    double total = 0.0;
    for (Int i = 0; i < n; ++i) {
        Int k = (i * 7 + (i >> 3)) & 31;
        double price = 0.5 + ((i * 13) & 63) * 0.03125;
        total += lines[k]->sell(1 + ((i >> 2) & 7), price);
    }
    return total;
}
}

BENCH_NOINLINE double stock_blend(Int n) {
    using namespace stock_workload;
    std::array<Line, 32> inventory{};
    std::array<Line *, 32> lines{};
    for (Int k = 0; k < 32; ++k) {
        inventory[k] = {k + 9, 1.0 + 0.125 * k};
        lines[k] = &inventory[k];
    }
    lines[27] = lines[5];
    double total = value_sales(lines, n);
    for (Int k = 0; k < 32; ++k) total += (k + 1) * lines[k]->units * lines[k]->cost;
    return total;
}
