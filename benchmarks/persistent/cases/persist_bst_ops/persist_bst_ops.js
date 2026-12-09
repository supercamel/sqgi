class PersistBstNode {
  constructor(k, v) { this.key = k; this.val = v; this.left = null; this.right = null; }
  insert(k, v) {
    if (k < this.key) {
      if (this.left === null) this.left = new PersistBstNode(k, v);
      else this.left.insert(k, v);
    } else if (k > this.key) {
      if (this.right === null) this.right = new PersistBstNode(k, v);
      else this.right.insert(k, v);
    } else {
      this.val = v;
    }
  }
  find(k) {
    let cur = this;
    while (cur !== null) {
      if (k === cur.key) return cur.val;
      cur = k < cur.key ? cur.left : cur.right;
    }
    return -1;
  }
  add_val(k, delta) {
    let cur = this;
    while (cur !== null) {
      if (k === cur.key) {
        cur.val = (cur.val + delta) & 0x3fffffff;
        return cur.val;
      }
      cur = k < cur.key ? cur.left : cur.right;
    }
    return 0;
  }
}

function persist_bst_ops_setup() {
  const root = new PersistBstNode(31, 1);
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
