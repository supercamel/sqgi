#pragma once
#include <stdexcept>

namespace try_catch_ns {
inline Int safe_step(Int x, Int d) {
    if (d == 0) throw 1;
    return (x * 7 + 13) / d;
}
} // namespace try_catch_ns

BENCH_NOINLINE Int try_catch_hot_guard(Int n) {
    Int total = 0;
    try {
        for (Int i = 0; i < n; ++i) {
            Int acc = (i * 11 + 5) & 255;
            for (Int k = 0; k < 4; ++k) {
                acc = (acc + ((i + k) * 3) + (acc >> 2)) & 0x3fffffff;
            }
            Int d = ((i & 63) == 63) ? 0 : ((i & 7) + 1);
            try {
                total = (total + try_catch_ns::safe_step(acc & 1023, d)) & 0x3fffffff;
            } catch (int) {
                total = (total + 99) & 0x3fffffff;
            }
        }
    } catch (...) {
        return -1;
    }
    return total;
}
