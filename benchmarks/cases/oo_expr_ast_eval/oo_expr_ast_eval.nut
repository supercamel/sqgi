class OoExprNode {
    function eval(x) { return 0 }
}

class OoConstExpr extends OoExprNode {
    val = 0
    constructor(v) { this.val = v }
    function eval(x) { return this.val }
}

class OoVarExpr extends OoExprNode {
    scale = 1
    constructor(s) { this.scale = s }
    function eval(x) { return x * this.scale }
}

class OoAddExpr extends OoExprNode {
    left = null
    right = null
    constructor(l, r) { this.left = l; this.right = r }
    function eval(x) { return this.left.eval(x) + this.right.eval(x) }
}

class OoSubExpr extends OoExprNode {
    left = null
    right = null
    constructor(l, r) { this.left = l; this.right = r }
    function eval(x) { return this.left.eval(x) - this.right.eval(x) }
}

class OoMulExpr extends OoExprNode {
    left = null
    right = null
    constructor(l, r) { this.left = l; this.right = r }
    function eval(x) { return this.left.eval(x) * this.right.eval(x) }
}

class OoClampExpr extends OoExprNode {
    inner = null
    lo = 0
    hi = 0
    constructor(inner, lo, hi) { this.inner = inner; this.lo = lo; this.hi = hi }
    function eval(x) {
        local v = this.inner.eval(x)
        if (v < this.lo) return this.lo
        if (v > this.hi) return this.hi
        return v
    }
}

function oo_expr_ast_eval_kernel(n) {
    // ((x * 2 + 5) * clamp(x * 3 - 20, -15, 45)) - (clamp(x + 7, 10, 50) * (x - 11))
    local left_branch = OoMulExpr(
        OoAddExpr(OoVarExpr(2), OoConstExpr(5)),
        OoClampExpr(OoSubExpr(OoVarExpr(3), OoConstExpr(20)), -15, 45)
    )
    local right_branch = OoMulExpr(
        OoClampExpr(OoAddExpr(OoVarExpr(1), OoConstExpr(7)), 10, 50),
        OoSubExpr(OoVarExpr(1), OoConstExpr(11))
    )
    local root = OoSubExpr(left_branch, right_branch)
    local total = 0
    for (local i = 0; i < n; i++) {
        local x = (i & 63) - 16
        total = (total + root.eval(x)) & 0x3fffffff
    }
    return total
}
