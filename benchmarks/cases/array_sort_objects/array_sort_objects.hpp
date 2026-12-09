#pragma once
#include <algorithm>
#include <vector>

namespace array_sort_obj_ns {
struct ScoreItem {
    Int id, score;
    ScoreItem(Int i, Int s) : id(i), score(s) {}
};
} // namespace array_sort_obj_ns

BENCH_NOINLINE Int array_sort_objects(Int n) {
    using namespace array_sort_obj_ns;
    std::vector<ScoreItem> items;
    items.reserve(12);
    for (Int k = 0; k < 12; ++k) items.emplace_back(k, (k * 37 + 11) & 255);
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        for (Int k = 0; k < 3; ++k) {
            ScoreItem &item = items[static_cast<size_t>((i + k * 4) % 12)];
            item.score = (item.score * 5 + i + k * 13 + 7) & 255;
        }
        std::sort(items.begin(), items.end(), [](const ScoreItem &a, const ScoreItem &b) {
            if (a.score != b.score) return a.score < b.score;
            return a.id < b.id;
        });
        total = (total + items[0].score + items[5].id * 7 + items[11].score * 3) & 0x3fffffff;
    }
    return total;
}
