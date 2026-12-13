#pragma once

BENCH_NOINLINE Int station_totals(Int n) {
    std::unordered_map<Int, std::vector<Int>> stations;
    for (Int i = 0; i < n; ++i) {
        const Int id = (i * 29) % 113;
        auto &row = stations[id];
        if (row.empty()) row.resize(2);
        row[0] += 1;
        row[1] += (i * 17) % 61 - 30;
    }
    Int total = 0;
    for (Int id = 0; id < 113; ++id) {
        auto it = stations.find(id);
        if (it != stations.end()) {
            const auto &row = it->second;
            total += (id + 1) * (31 * row[0] + row[1]);
        }
    }
    return total;
}
