#pragma once

BENCH_NOINLINE Int dual_integrator(Int n) {
    auto make_integrator = [](Int state, Int weight) {
        return [state, weight](Int sample) mutable {
            state = (state * weight + sample) & 65535;
            return state;
        };
    };
    auto left = make_integrator(13, 3);
    auto right = make_integrator(91, 5);
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        auto &update = (i & 4) == 0 ? left : right;
        total += update(i & 255);
    }
    return total + left(0) - right(0);
}
