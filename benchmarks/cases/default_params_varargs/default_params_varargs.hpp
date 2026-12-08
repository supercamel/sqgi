#pragma once
#include <initializer_list>

namespace dp_var_ns {
inline Int clamp_scale(Int v, Int lo = 0, Int hi = 255, Int mult = 3) {
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return v * mult;
}
inline Int var_mix(Int seed, std::initializer_list<Int> args) {
    Int acc = seed;
    Int i = 0;
    for (Int val : args) {
        acc = (acc * 5 + val + i) & 0x3fffffff;
        ++i;
    }
    return acc;
}
} // namespace dp_var_ns

BENCH_NOINLINE Int default_params_varargs(Int n) {
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int x = (i * 19) & 511;
        Int a = dp_var_ns::clamp_scale(x);
        Int b = dp_var_ns::clamp_scale(x, 20);
        Int c = dp_var_ns::clamp_scale(x, 10, 120, 2);
        Int d = dp_var_ns::var_mix(i & 31, {a & 63, b & 63});
        Int e = dp_var_ns::var_mix(d & 63, {a & 31, b & 31, c & 31, i & 15});
        total = (total + a + b + c + d + e) & 0x3fffffff;
    }
    return total;
}
