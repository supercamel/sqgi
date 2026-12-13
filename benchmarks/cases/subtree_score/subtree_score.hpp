#pragma once

namespace subtree_score_workload {
struct Scorer {
    Int visits = 0;
    Int score(Int seed, Int depth) {
        ++visits;
        if (depth == 0 || (seed & 7) == 0) return seed;
        const Int left = score((seed * 13 + 17) & 1023, depth - 1);
        const Int right = score((seed + left * 3 + 5) & 1023, depth - 1);
        return (left * 7 + right + seed) & 1023;
    }
};
}

BENCH_NOINLINE Int subtree_score(Int n) {
    subtree_score_workload::Scorer scorer;
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        const Int score = scorer.score((i * 19 + total) & 1023, 2 + (i & 1));
        total = (total + score + scorer.visits) & 0x3fffffff;
    }
    return total;
}
