#pragma once
#include <algorithm>

BENCH_NOINLINE Int ranked_feed(Int n) {
    struct Entry {
        Int id, rank;
        std::string column;
    };
    const std::unordered_map<std::string, Int> weights{{"normal",11},{"boost",17}};
    std::array<Entry,6> rows;
    std::array<Entry *,6> items;
    for (Int j = 0; j < 6; ++j) {
        rows[j] = {j, j, j & 1 ? "boost" : "normal"};
        items[j] = &rows[j];
    }
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        auto &row = *items[(i + total) % 6];
        if ((i & 7) == 3) row.column = row.column == "normal" ? "boost" : "normal";
        row.rank = ((row.rank + weights.at(row.column) + i) & 127) * 8 + row.id;
        std::sort(items.begin(), items.end(), [](Entry *a, Entry *b){ return a->rank < b->rank; });
        total = (total + row.id + items[0]->rank + items[4]->rank * 3) & 65535;
    }
    return total + items[2]->rank * 7 + items[5]->id;
}
