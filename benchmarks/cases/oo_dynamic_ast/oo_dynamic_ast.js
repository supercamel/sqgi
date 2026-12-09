class OoDynAst {
  eval(x) { return 0; }
}
class OoDynConst extends OoDynAst {
  constructor(v) { super(); this.v = v; }
  eval(x) { return this.v; }
}
class OoDynVar extends OoDynAst {
  constructor(s) { super(); this.s = s; }
  eval(x) { return x * this.s; }
}
class OoDynAdd extends OoDynAst {
  constructor(l, r) { super(); this.l = l; this.r = r; }
  eval(x) { return this.l.eval(x) + this.r.eval(x); }
}
class OoDynSub extends OoDynAst {
  constructor(l, r) { super(); this.l = l; this.r = r; }
  eval(x) { return this.l.eval(x) - this.r.eval(x); }
}
class OoDynMul extends OoDynAst {
  constructor(l, r) { super(); this.l = l; this.r = r; }
  eval(x) { return (this.l.eval(x) * this.r.eval(x)) & 0x3fffffff; }
}

function oo_dynamic_ast_kernel(n) {
  const nodes = [];
  for (let k = 0; k < 8; k++) {
    if ((k & 1) === 0) nodes.push(new OoDynVar((k & 3) + 1));
    else nodes.push(new OoDynConst(k * 3 - 7));
  }
  for (let k = 0; k < 7; k++) {
    const a = nodes[k * 2];
    const b = nodes[k * 2 + 1];
    const op = k % 3;
    if (op === 0) nodes.push(new OoDynAdd(a, b));
    else if (op === 1) nodes.push(new OoDynSub(a, b));
    else nodes.push(new OoDynMul(a, b));
  }
  const root = nodes[nodes.length - 1];
  let total = 0;
  for (let i = 0; i < n; i++) {
    const x = (i & 31) - 8;
    total = (total + root.eval(x)) & 0x3fffffff;
  }
  return total;
}
