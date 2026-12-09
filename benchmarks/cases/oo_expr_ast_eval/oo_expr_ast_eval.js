class OoExprNode {
  eval(x) { return 0; }
}

class OoConstExpr extends OoExprNode {
  constructor(v) { super(); this.val = v; }
  eval(x) { return this.val; }
}

class OoVarExpr extends OoExprNode {
  constructor(s) { super(); this.scale = s; }
  eval(x) { return x * this.scale; }
}

class OoAddExpr extends OoExprNode {
  constructor(l, r) { super(); this.left = l; this.right = r; }
  eval(x) { return this.left.eval(x) + this.right.eval(x); }
}

class OoSubExpr extends OoExprNode {
  constructor(l, r) { super(); this.left = l; this.right = r; }
  eval(x) { return this.left.eval(x) - this.right.eval(x); }
}

class OoMulExpr extends OoExprNode {
  constructor(l, r) { super(); this.left = l; this.right = r; }
  eval(x) { return this.left.eval(x) * this.right.eval(x); }
}

class OoClampExpr extends OoExprNode {
  constructor(inner, lo, hi) { super(); this.inner = inner; this.lo = lo; this.hi = hi; }
  eval(x) {
    const v = this.inner.eval(x);
    if (v < this.lo) return this.lo;
    if (v > this.hi) return this.hi;
    return v;
  }
}

function oo_expr_ast_eval_kernel(n) {
  const leftBranch = new OoMulExpr(
    new OoAddExpr(new OoVarExpr(2), new OoConstExpr(5)),
    new OoClampExpr(new OoSubExpr(new OoVarExpr(3), new OoConstExpr(20)), -15, 45)
  );
  const rightBranch = new OoMulExpr(
    new OoClampExpr(new OoAddExpr(new OoVarExpr(1), new OoConstExpr(7)), 10, 50),
    new OoSubExpr(new OoVarExpr(1), new OoConstExpr(11))
  );
  const root = new OoSubExpr(leftBranch, rightBranch);
  let total = 0;
  for (let i = 0; i < n; i++) {
    const x = (i & 63) - 16;
    total = (total + root.eval(x)) & 0x3fffffff;
  }
  return total;
}
