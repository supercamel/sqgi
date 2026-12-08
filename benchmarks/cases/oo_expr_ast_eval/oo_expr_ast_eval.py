class OoExprNode:
    def eval(self, x):
        return 0


class OoConstExpr(OoExprNode):
    def __init__(self, v):
        self.val = v

    def eval(self, x):
        return self.val


class OoVarExpr(OoExprNode):
    def __init__(self, s):
        self.scale = s

    def eval(self, x):
        return x * self.scale


class OoAddExpr(OoExprNode):
    def __init__(self, l, r):
        self.left = l
        self.right = r

    def eval(self, x):
        return self.left.eval(x) + self.right.eval(x)


class OoSubExpr(OoExprNode):
    def __init__(self, l, r):
        self.left = l
        self.right = r

    def eval(self, x):
        return self.left.eval(x) - self.right.eval(x)


class OoMulExpr(OoExprNode):
    def __init__(self, l, r):
        self.left = l
        self.right = r

    def eval(self, x):
        return self.left.eval(x) * self.right.eval(x)


class OoClampExpr(OoExprNode):
    def __init__(self, inner, lo, hi):
        self.inner = inner
        self.lo = lo
        self.hi = hi

    def eval(self, x):
        v = self.inner.eval(x)
        if v < self.lo:
            return self.lo
        if v > self.hi:
            return self.hi
        return v


def oo_expr_ast_eval_kernel(n):
    left_branch = OoMulExpr(
        OoAddExpr(OoVarExpr(2), OoConstExpr(5)),
        OoClampExpr(OoSubExpr(OoVarExpr(3), OoConstExpr(20)), -15, 45),
    )
    right_branch = OoMulExpr(
        OoClampExpr(OoAddExpr(OoVarExpr(1), OoConstExpr(7)), 10, 50),
        OoSubExpr(OoVarExpr(1), OoConstExpr(11)),
    )
    root = OoSubExpr(left_branch, right_branch)
    total = 0
    for i in range(n):
        x = (i & 63) - 16
        total = (total + root.eval(x)) & 0x3fffffff
    return total
