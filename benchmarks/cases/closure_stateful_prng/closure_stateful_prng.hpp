#pragma once
#include <functional>

BENCH_NOINLINE Int closure_stateful_prng(Int n) {
    auto make_lcg = [](Int seed) -> std::function<Int()> {
        Int state = seed & 0x3fffffff;
        return [state]() mutable -> Int {
            state = (state * 48271 + 12345) & 0x3fffffff;
            return state;
        };
    };
    auto make_accum = [](Int init, Int step) -> std::function<Int(Int)> {
        Int acc = init;
        return [acc, step](Int x) mutable -> Int {
            acc = (acc + x * step) & 0x3fffffff;
            return acc;
        };
    };
    auto r1 = make_lcg(1337);
    auto r2 = make_lcg(424242);
    auto acc = make_accum(7, 3);
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int a = r1();
        Int b = r2();
        total = acc(((a ^ b) >> 8) & 1023);
    }
    return total;
}
