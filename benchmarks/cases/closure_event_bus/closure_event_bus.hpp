#pragma once
#include <array>
#include <functional>

BENCH_NOINLINE Int closure_event_bus(Int n) {
    Int c0 = 1, c1 = 5, c2 = 13, c3 = 29;
    std::array<std::function<Int(Int)>, 4> handlers = {{
        [&c0](Int v) -> Int { c0 = (c0 + v * 3) & 0x3fffffff; return c0; },
        [&c1](Int v) -> Int { c1 = (c1 ^ (v * 7 + 1)) & 0x3fffffff; return c1; },
        [&c2](Int v) -> Int { c2 = (c2 + ((v + 11) >> 1)) & 0x3fffffff; return c2; },
        [&c3](Int v) -> Int { c3 = (c3 + v * v + 1) & 0x3fffffff; return c3; },
    }};
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        total = (total + handlers[static_cast<size_t>(i & 3)](i & 63)
            + handlers[static_cast<size_t>((i * 3 + 1) & 3)]((i >> 2) & 31)) & 0x3fffffff;
    }
    return total;
}
