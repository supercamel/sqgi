#pragma once

namespace decision_dag_workload {
struct DecisionNode {
    Int bit, score;
    DecisionNode *low, *high;

    Int classify(Int x) {
        Int result = 0;
        for (auto *node = this; node;) {
            node->score = (node->score * 3 + x) & 255;
            result += node->score;
            node = (x & node->bit) == 0 ? node->low : node->high;
        }
        return result;
    }
};

inline Int classify_values(DecisionNode &root, Int n) {
    Int total = 0;
    for (Int i = 0; i < n; ++i)
        total = (total + root.classify((i * 37 + (i >> 4)) & 255)) & 0x3fffffff;
    return total;
}
}

BENCH_NOINLINE Int decision_dag(Int n) {
    using namespace decision_dag_workload;
    std::array<DecisionNode, 19> nodes{};
    for (Int k = 0; k < 19; ++k) {
        auto &node = nodes[k];
        node.bit = 1 << (k & 7);
        node.score = k + 3;
        if (k >= 2) node.low = &nodes[k - 2];
        if (k >= 3) node.high = &nodes[k - 3];
    }
    Int score = classify_values(nodes[18], n);
    for (Int k = 0; k < 19; ++k) score += (k + 1) * nodes[k].score;
    return score;
}
