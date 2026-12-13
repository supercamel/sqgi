class ChainItem {
  constructor(k, rest) {
    this.id = k;
    this.next = rest;
  }
}

class ChainCursor {
  constructor() {
    this.pending = null;
    this.done = null;
    for (let k = 19; k > 0; --k)
      this.pending = new ChainItem(k, this.pending);
  }
  advance() {
    const item = this.pending;
    this.pending = item.next;
    item.next = this.done;
    this.done = item;
    if (this.pending === null) {
      this.pending = this.done;
      this.done = null;
    }
    return item.id;
  }
}

function reverseSteps(cursor, n) {
  let score = 0;
  for (let i = 0; i < n; ++i)
    score = (score + cursor.advance() * (1 + (i & 31))) & 0x3fffffff;
  return score;
}

function reverse_chain_kernel(n) {
  const cursor = new ChainCursor();
  let score = reverseSteps(cursor, n);
  let item = cursor.pending;
  for (let k = 1; k <= 19; ++k) {
    if (k === 20 - (n % 19)) {
      if (item !== null) throw new Error("pending length");
      item = cursor.done;
    }
    score += item.id * k;
    item = item.next;
  }
  if (item !== null) throw new Error("chain length");
  return score;
}
