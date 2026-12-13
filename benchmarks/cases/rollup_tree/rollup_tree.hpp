#pragma once

BENCH_NOINLINE double rollup_tree(Int n) {
    struct Node {
        double weight, last;
        std::vector<Node> children;
        double rollup(double x) {
            double subtotal = x * weight + last * 0.125;
            last = x;
            for (size_t j = 0; j < children.size(); ++j)
                subtotal += children[j].rollup(x + j + 1);
            return subtotal;
        }
    };
    Node root{0.75, 0, {}};
    for (Int j = 1; j <= 3; ++j) {
        root.children.push_back({-0.5 * j, 0, {}});
        for (Int k = 0; k < j; ++k)
            root.children.back().children.push_back({0.25 * (k + 1), 0, {}});
    }
    double total = 0.0;
    for (Int i = 0; i < n; ++i) total += root.rollup(((i * 7) & 31) * 0.25 - 4.0);
    return total;
}
