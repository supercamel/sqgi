class OoRingQueue {
  constructor(cap) {
    this.buf = new Array(cap).fill(0);
    this.cap = cap;
    this.mask = cap - 1;
    this.head = 0;
    this.tail = 0;
    this.count = 0;
  }
  is_empty() { return this.count === 0; }
  is_full() { return this.count === this.cap; }
  size() { return this.count; }
  push(v) {
    if (this.count === this.cap) return false;
    this.buf[this.tail] = v;
    this.tail = (this.tail + 1) & this.mask;
    this.count = this.count + 1;
    return true;
  }
  peek() {
    if (this.count === 0) return -1;
    return this.buf[this.head];
  }
  pop() {
    if (this.count === 0) return -1;
    const v = this.buf[this.head];
    this.head = (this.head + 1) & this.mask;
    this.count = this.count - 1;
    return v;
  }
}

function oo_ring_queue_kernel(n) {
  const qa = new OoRingQueue(16);
  const qb = new OoRingQueue(16);
  let total = 0;
  for (let i = 0; i < n; i++) {
    for (let k = 0; k < 4; k++) {
      qa.push((i * 13 + k * 7) & 4095);
    }
    while (!qa.is_empty() && !qb.is_full()) {
      const v = qa.pop();
      qb.push((v * 3 + 5) & 4095);
    }
    for (let k = 0; k < 3; k++) {
      if (!qb.is_empty()) {
        total = (total + qb.peek() + qb.pop()) & 0x3fffffff;
      }
    }
    total = (total + qa.size() + qb.size()) & 0x3fffffff;
  }
  return total;
}
