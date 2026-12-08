#pragma once
#include <array>
#include <string>
#include <unordered_map>

BENCH_NOINLINE Int foreach_array_table(Int n) {
    std::array<Int, 16> arr = {{3, 11, 7, 19, 2, 13, 5, 17, 23, 29, 31, 37, 41, 43, 47, 53}};
    std::unordered_map<std::string, Int> tbl = {
        {"alpha", 10}, {"beta", 20}, {"gamma", 30}, {"delta", 40},
        {"eps", 50}, {"zeta", 60}, {"eta", 70}, {"theta", 80},
    };
    const std::string keys[8] = {"alpha", "beta", "gamma", "delta", "eps", "zeta", "eta", "theta"};
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int asum = 0;
        for (size_t idx = 0; idx < arr.size(); ++idx) {
            asum = asum + arr[idx] * static_cast<Int>(idx + 1);
        }
        arr[static_cast<size_t>(i & 15)] = (arr[static_cast<size_t>(i & 15)] + 3) & 255;
        total = (total + asum) & 0x3fffffff;
        if ((i & 3) == 0) {
            Int tsum = 0;
            for (const auto &kv : tbl) {
                tsum = tsum + static_cast<Int>(kv.first.size()) * 17 + kv.second;
            }
            const std::string &mk = keys[static_cast<size_t>((i >> 2) & 7)];
            tbl[mk] = (tbl[mk] + 5) & 511;
            total = (total + tsum) & 0x3fffffff;
        }
    }
    return total;
}
