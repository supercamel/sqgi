class OoBstNode {
  constructor(k, v) {
    this.key = k;
    this.val = v;
    this.left = null;
    this.right = null;
  }
  insert(k, v) {
    if (k < this.key) {
      if (this.left === null) this.left = new OoBstNode(k, v);
      else this.left.insert(k, v);
    } else if (k > this.key) {
      if (this.right === null) this.right = new OoBstNode(k, v);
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

function oo_bst_dynamic_kernel(n) {
  const root = new OoBstNode(31, 1);
  for (let i = 0; i < 31; i++) {
    const k = (i * 19 + 7) & 63;
    root.insert(k, i + 1);
  }
  let total = 0;
  for (let i = 0; i < n; i++) {
    const q = (i * 11 + 3) & 63;
    const v = root.find(q);
    if (v >= 0) total = (total + v) & 0x3fffffff;
    if ((i & 7) === 0) {
      const uk = ((i >> 3) * 19 + 7) & 63;
      total = (total + root.add_val(uk, 3)) & 0x3fffffff;
    }
  }
  return total;
}
