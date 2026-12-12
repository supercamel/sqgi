class DecisionNode {
  constructor(k) {
    this.bit = 1 << (k & 7);
    this.score = k + 3;
    this.low = this.high = null;
  }
  classify(x) {
    let result = 0;
    for (let node = this; node !== null;) {
      node.score = (node.score * 3 + x) & 255;
      result += node.score;
      node = (x & node.bit) === 0 ? node.low : node.high;
    }
    return result;
  }
}

function classifyValues(root, n) {
  let total = 0;
  for (let i = 0; i < n; ++i)
    total = (total + root.classify((i * 37 + (i >> 4)) & 255)) & 0x3fffffff;
  return total;
}

function decision_dag_kernel(n) {
  const nodes = [];
  for (let k = 0; k < 19; ++k) {
    const node = new DecisionNode(k);
    if (k >= 2) node.low = nodes[k - 2];
    if (k >= 3) node.high = nodes[k - 3];
    nodes.push(node);
  }
  let score = classifyValues(nodes[18], n);
  for (let k = 0; k < nodes.length; ++k) score += (k + 1) * nodes[k].score;
  return score;
}
