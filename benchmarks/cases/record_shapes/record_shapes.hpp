#pragma once

BENCH_NOINLINE Int record_shapes(Int n) {
    std::unordered_map<std::string, Int> rows[] = {
        {{"v",1}}, {{"v",2},{"tax",3}}, {{"id",4},{"v",3}}, {{"tax",7},{"v",4},{"id",1}},
        {{"kind",3},{"id",7},{"v",5}}, {{"v",6},{"kind",2},{"tax",5}},
        {{"v",7},{"id",2}}, {{"id",1},{"tax",6},{"v",8}}
    };
    const std::string tax_key = "tax", value_key = "v";
    Int sum = 0;
    for (Int i = 0; i < n; ++i) {
        auto &row = rows[(i ^ (i >> 3)) & 7];
        auto it = row.find(tax_key);
        Int fee = it != row.end() ? it->second : 0;
        Int &v = row.at(value_key);
        v = (v * 3 + fee + i) & 1023;
        sum = (sum + v) & 0x3fffffff;
    }
    return sum;
}
