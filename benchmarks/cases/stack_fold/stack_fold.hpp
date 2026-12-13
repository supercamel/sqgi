#pragma once
#include <vector>

BENCH_NOINLINE Int stack_fold(Int n) {
    std::vector<Int> stack;
    const auto &view = stack;
    Int total = 0;
    auto drain = [&]() {
        while (!view.empty()) {
            total = (total * 31 + stack.back()) & 0x3fffffff;
            stack.pop_back();
        }
    };
    for (Int i = 0; i < n; ++i) {
        const Int value = ((i * 59) ^ (i >> 3)) & 1023;
        stack.push_back(value);
        if ((value & 63) == 7 || view.size() >= 96) drain();
    }
    drain();
    return total;
}
