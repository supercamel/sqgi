#pragma once
#include <string>
#include <unordered_map>
#include <vector>

BENCH_NOINLINE Int table_nested_index(Int n) {
    const std::string keys[8] = {"red", "green", "blue", "gold", "cyan", "lime", "pink", "gray"};
    std::unordered_map<std::string, std::vector<Int>> index;
    for (Int ki = 0; ki < 8; ++ki) {
        std::vector<Int> bucket;
        bucket.reserve(6);
        for (Int j = 0; j < 6; ++j) bucket.push_back((ki * 13 + j * 7 + 1) & 127);
        index[keys[ki]] = std::move(bucket);
    }
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        const std::string &k = keys[(i * 3 + 1) & 7];
        std::vector<Int> &b = index[k];
        Int s = 0;
        for (Int v : b) s = s + v;
        size_t pos = static_cast<size_t>(i % 6);
        b[pos] = (b[pos] + (i & 15)) & 255;
        total = (total + s) & 0x3fffffff;
    }
    return total;
}
