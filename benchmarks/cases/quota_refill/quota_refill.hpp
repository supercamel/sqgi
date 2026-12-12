#pragma once

namespace quota_refill_workload {
struct Row { Int credit, ticks, rate; };
using Rows = std::array<Row, 29>;

inline Int refill_rows(Rows &rows, Int n, Int width, Int start) {
    Int used = 0;
    for (Int i = 0; i < n; ++i) {
        auto &r = rows[(i * 11 + start) % width];
        r.credit = (r.credit + r.rate + (i & 15)) & 4095;
        r.ticks++;
        used = (used + (r.credit >> 3) * r.ticks) & 0x3fffffff;
    }
    return used;
}
}

BENCH_NOINLINE Int quota_refill(Int n) {
    using namespace quota_refill_workload;
    Rows rows{};
    for (Int k = 0; k < 29; ++k) rows[k] = {k, 0, k + 7};
    Int score = refill_rows(rows, n, rows.size(), 9);
    for (const auto &r : rows) score += r.credit + r.ticks;
    return score;
}
