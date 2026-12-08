#pragma once
#include <memory>
#include <vector>

namespace oo_dyn_ast_ns {
struct Node {
    virtual ~Node() = default;
    virtual Int eval(Int x) const = 0;
};
struct ConstNode final : Node {
    Int v;
    explicit ConstNode(Int v_) : v(v_) {}
    Int eval(Int) const override { return v; }
};
struct VarNode final : Node {
    Int s;
    explicit VarNode(Int s_) : s(s_) {}
    Int eval(Int x) const override { return x * s; }
};
struct AddNode final : Node {
    const Node *l, *r;
    AddNode(const Node *l_, const Node *r_) : l(l_), r(r_) {}
    Int eval(Int x) const override { return l->eval(x) + r->eval(x); }
};
struct SubNode final : Node {
    const Node *l, *r;
    SubNode(const Node *l_, const Node *r_) : l(l_), r(r_) {}
    Int eval(Int x) const override { return l->eval(x) - r->eval(x); }
};
struct MulNode final : Node {
    const Node *l, *r;
    MulNode(const Node *l_, const Node *r_) : l(l_), r(r_) {}
    Int eval(Int x) const override { return (l->eval(x) * r->eval(x)) & 0x3fffffff; }
};
} // namespace oo_dyn_ast_ns

BENCH_NOINLINE Int oo_dynamic_ast(Int n) {
    using namespace oo_dyn_ast_ns;
    std::vector<std::unique_ptr<Node>> nodes;
    nodes.reserve(15);
    for (Int k = 0; k < 8; ++k) {
        if ((k & 1) == 0) nodes.push_back(std::unique_ptr<Node>(new VarNode((k & 3) + 1)));
        else nodes.push_back(std::unique_ptr<Node>(new ConstNode(k * 3 - 7)));
    }
    for (Int k = 0; k < 7; ++k) {
        const Node *a = nodes[static_cast<size_t>(k * 2)].get();
        const Node *b = nodes[static_cast<size_t>(k * 2 + 1)].get();
        Int op = k % 3;
        if (op == 0) nodes.push_back(std::unique_ptr<Node>(new AddNode(a, b)));
        else if (op == 1) nodes.push_back(std::unique_ptr<Node>(new SubNode(a, b)));
        else nodes.push_back(std::unique_ptr<Node>(new MulNode(a, b)));
    }
    const Node *root = nodes.back().get();
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int x = (i & 31) - 8;
        total = (total + root->eval(x)) & 0x3fffffff;
    }
    return total;
}
