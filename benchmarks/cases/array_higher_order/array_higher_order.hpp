#pragma once
#include <array>
#include <vector>

BENCH_NOINLINE Int array_higher_order(Int n) {
    std::array<Int, 16> data;
    for (size_t k = 0; k < 16; ++k) data[k] = static_cast<Int>(k) * 4 + (static_cast<Int>(k) & 1) * 3 + 2;
    std::vector<Int> filtered, mapped;
    filtered.reserve(16);
    mapped.reserve(16);
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        data[static_cast<size_t>(i & 15)] = (i * 17 + 8) & 127;
        filtered.clear();
        for (size_t idx = 0; idx < 16; ++idx) {
            if (((data[idx] + static_cast<Int>(idx)) & 1) == 0) filtered.push_back(data[idx]);
        }
        mapped.clear();
        for (Int val : filtered) mapped.push_back(val * 3 + 1);
        Int s = 0;
        for (Int cur : mapped) s = (s + cur) & 0x3fffffff;
        total = (total + s) & 0x3fffffff;
    }
    return total;
}
