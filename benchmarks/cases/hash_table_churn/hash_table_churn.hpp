#pragma once

BENCH_NOINLINE Int hash_table_churn(Int n) {
    static const std::string keys[8] = {"k0", "k1", "k2", "k3", "k4", "k5", "k6", "k7"};
    std::unordered_map<std::string, Int> tbl;
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        for (int k = 0; k < 8; ++k) {
            tbl[keys[(i + k) & 7]] = i + k * 3;
        }
        for (int k = 0; k < 4; ++k) {
            auto it = tbl.find(keys[(i + k * 2) & 7]);
            if (it != tbl.end()) {
                total += it->second;
                tbl.erase(it);
            }
        }
        total += static_cast<Int>(tbl.size());
    }
    return total;
}
