#pragma once
#include <memory>

namespace oo_expr_ns {
struct ExprNode {
    virtual ~ExprNode() = default;
    virtual Int eval(Int x) const = 0;
};

struct ConstExpr final : ExprNode {
    Int val;
    explicit ConstExpr(Int v) : val(v) {}
    Int eval(Int) const override { return val; }
};

struct VarExpr final : ExprNode {
    Int scale;
    explicit VarExpr(Int s) : scale(s) {}
    Int eval(Int x) const override { return x * scale; }
};

struct AddExpr final : ExprNode {
    std::unique_ptr<ExprNode> left, right;
    AddExpr(std::unique_ptr<ExprNode> l, std::unique_ptr<ExprNode> r)
        : left(std::move(l)), right(std::move(r)) {}
    Int eval(Int x) const override { return left->eval(x) + right->eval(x); }
};

struct SubExpr final : ExprNode {
    std::unique_ptr<ExprNode> left, right;
    SubExpr(std::unique_ptr<ExprNode> l, std::unique_ptr<ExprNode> r)
        : left(std::move(l)), right(std::move(r)) {}
    Int eval(Int x) const override { return left->eval(x) - right->eval(x); }
};

struct MulExpr final : ExprNode {
    std::unique_ptr<ExprNode> left, right;
    MulExpr(std::unique_ptr<ExprNode> l, std::unique_ptr<ExprNode> r)
        : left(std::move(l)), right(std::move(r)) {}
    Int eval(Int x) const override { return left->eval(x) * right->eval(x); }
};

struct ClampExpr final : ExprNode {
    std::unique_ptr<ExprNode> inner;
    Int lo, hi;
    ClampExpr(std::unique_ptr<ExprNode> in, Int lo_, Int hi_)
        : inner(std::move(in)), lo(lo_), hi(hi_) {}
    Int eval(Int x) const override {
        Int v = inner->eval(x);
        if (v < lo) return lo;
        if (v > hi) return hi;
        return v;
    }
};
} // namespace oo_expr_ns

BENCH_NOINLINE Int oo_expr_ast_eval(Int n) {
    using namespace oo_expr_ns;
    std::unique_ptr<ExprNode> left_branch(new MulExpr(
        std::unique_ptr<ExprNode>(new AddExpr(
            std::unique_ptr<ExprNode>(new VarExpr(2)),
            std::unique_ptr<ExprNode>(new ConstExpr(5)))),
        std::unique_ptr<ExprNode>(new ClampExpr(
            std::unique_ptr<ExprNode>(new SubExpr(
                std::unique_ptr<ExprNode>(new VarExpr(3)),
                std::unique_ptr<ExprNode>(new ConstExpr(20)))),
            -15, 45))));
    std::unique_ptr<ExprNode> right_branch(new MulExpr(
        std::unique_ptr<ExprNode>(new ClampExpr(
            std::unique_ptr<ExprNode>(new AddExpr(
                std::unique_ptr<ExprNode>(new VarExpr(1)),
                std::unique_ptr<ExprNode>(new ConstExpr(7)))),
            10, 50)),
        std::unique_ptr<ExprNode>(new SubExpr(
            std::unique_ptr<ExprNode>(new VarExpr(1)),
            std::unique_ptr<ExprNode>(new ConstExpr(11))))));
    std::unique_ptr<ExprNode> root(new SubExpr(std::move(left_branch), std::move(right_branch)));
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int x = (i & 63) - 16;
        total = (total + root->eval(x)) & 0x3fffffff;
    }
    return total;
}
