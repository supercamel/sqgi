#pragma once
#include <functional>

BENCH_NOINLINE Int closure_pipeline(Int n) {
    auto make_stage = [](Int bias) {
        Int state = bias;
        return [bias, state](Int v) mutable {
            state = (state * 5 + v + bias) & 4095;
            return state;
        };
    };
    std::array<std::function<Int(Int)>, 4> stages{{
        make_stage(1), make_stage(3), make_stage(7), make_stage(9)
    }};
    Int sum = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 31) == 31) stages[(i >> 5) & 3] = make_stage(sum & 255);
        Int v = i & 127;
        for (auto &stage : stages) v = stage(v);
        sum = (sum + v) & 0x3fffffff;
    }
    return sum;
}
