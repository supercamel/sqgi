#pragma once
#include <array>

namespace oo_method_loop_ns {
struct FieldSolver {
    std::array<double, 16> data;
    double alpha, bias;
    explicit FieldSolver(double a) : alpha(a), bias(0.0625) {
        for (size_t i = 0; i < 16; ++i) data[i] = static_cast<double>(static_cast<Int>(i) - 7) * 0.25;
    }
    double advance(double inject) {
        double acc = 0.0;
        double prev = data[15];
        for (size_t k = 0; k < 16; ++k) {
            double cur = data[k];
            double next = data[(k + 1) & 15];
            double v = cur + alpha * (prev + next - 2.0 * cur) + bias;
            v = v * 0.9375;
            data[k] = v;
            prev = cur;
            acc = acc + v;
        }
        data[0] = data[0] + inject;
        return acc;
    }
};
} // namespace oo_method_loop_ns

BENCH_NOINLINE double oo_method_loop(Int n) {
    oo_method_loop_ns::FieldSolver solver(0.125);
    double total = 0.0;
    for (Int i = 0; i < n; ++i) {
        double inj = static_cast<double>((i & 7) - 3) * 0.0625;
        total = total + solver.advance(inj) * 0.001;
    }
    return total;
}
