#pragma once
#include <memory>

namespace oo_bst_ns {
struct Node {
    Int key, val;
    std::unique_ptr<Node> left, right;
    Node(Int k, Int v) : key(k), val(v) {}
    void insert(Int k, Int v) {
        if (k < key) {
            if (!left) left.reset(new Node(k, v));
            else left->insert(k, v);
        } else if (k > key) {
            if (!right) right.reset(new Node(k, v));
            else right->insert(k, v);
        } else {
            val = v;
        }
    }
    Int find(Int k) const {
        const Node *cur = this;
        while (cur) {
            if (k == cur->key) return cur->val;
            cur = (k < cur->key) ? cur->left.get() : cur->right.get();
        }
        return -1;
    }
    Int add_val(Int k, Int delta) {
        Node *cur = this;
        while (cur) {
            if (k == cur->key) {
                cur->val = (cur->val + delta) & 0x3fffffff;
                return cur->val;
            }
            cur = (k < cur->key) ? cur->left.get() : cur->right.get();
        }
        return 0;
    }
};
} // namespace oo_bst_ns

BENCH_NOINLINE Int oo_bst_dynamic(Int n) {
    oo_bst_ns::Node root(31, 1);
    for (Int i = 0; i < 31; ++i) {
        Int k = (i * 19 + 7) & 63;
        root.insert(k, i + 1);
    }
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int q = (i * 11 + 3) & 63;
        Int v = root.find(q);
        if (v >= 0) total = (total + v) & 0x3fffffff;
        if ((i & 7) == 0) {
            Int uk = ((i >> 3) * 19 + 7) & 63;
            total = (total + root.add_val(uk, 3)) & 0x3fffffff;
        }
    }
    return total;
}
