function persist_poly_ast_setup() {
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
  return nodes[nodes.length - 1];
}

function persist_poly_ast_step(root, i) {
  const x = (i & 31) - 8;
  return root.eval(x) & 0x3fffffff;
}
globalThis.persist_poly_ast_setup = persist_poly_ast_setup;
globalThis.persist_poly_ast_step = persist_poly_ast_step;
