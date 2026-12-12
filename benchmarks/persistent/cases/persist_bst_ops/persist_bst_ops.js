function persist_bst_ops_setup() {
  const root = new OoBstNode(31, 1);
  for (let i = 0; i < 31; i++) {
    const k = (i * 19 + 7) & 63;
    root.insert(k, i + 1);
  }
  return root;
}

function persist_bst_ops_step(root, i) {
  const q = (i * 11 + 3) & 63;
  const v = root.find(q);
  let out = v >= 0 ? v : 0;
  if ((i & 7) === 0) {
    const uk = ((i >> 3) * 19 + 7) & 63;
    out = (out + root.add_val(uk, 3)) & 0x3fffffff;
  }
  return out;
}
globalThis.persist_bst_ops_setup = persist_bst_ops_setup;
globalThis.persist_bst_ops_step = persist_bst_ops_step;
