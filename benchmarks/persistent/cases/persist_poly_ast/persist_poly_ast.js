class PersistAst { eval(x) { return 0; } }
class PersistConst extends PersistAst {
  constructor(v) { super(); this.v = v; }
  eval(x) { return this.v; }
}
class PersistVar extends PersistAst {
  constructor(s) { super(); this.s = s; }
  eval(x) { return x * this.s; }
}
class PersistAdd extends PersistAst {
  constructor(l, r) { super(); this.l = l; this.r = r; }
  eval(x) { return this.l.eval(x) + this.r.eval(x); }
}
class PersistSub extends PersistAst {
  constructor(l, r) { super(); this.l = l; this.r = r; }
  eval(x) { return this.l.eval(x) - this.r.eval(x); }
}
class PersistMul extends PersistAst {
  constructor(l, r) { super(); this.l = l; this.r = r; }
  eval(x) { return (this.l.eval(x) * this.r.eval(x)) & 0x3fffffff; }
}

function persist_poly_ast_setup() {
  const nodes = [];
  for (let k = 0; k < 8; k++) {
    if ((k & 1) === 0) nodes.push(new PersistVar((k & 3) + 1));
    else nodes.push(new PersistConst(k * 3 - 7));
  }
  for (let k = 0; k < 7; k++) {
    const a = nodes[k * 2];
    const b = nodes[k * 2 + 1];
    const op = k % 3;
    if (op === 0) nodes.push(new PersistAdd(a, b));
    else if (op === 1) nodes.push(new PersistSub(a, b));
    else nodes.push(new PersistMul(a, b));
  }
  return nodes[nodes.length - 1];
}

function persist_poly_ast_step(root, i) {
  const x = (i & 31) - 8;
  return root.eval(x) & 0x3fffffff;
}
globalThis.persist_poly_ast_setup = persist_poly_ast_setup;
globalThis.persist_poly_ast_step = persist_poly_ast_step;
