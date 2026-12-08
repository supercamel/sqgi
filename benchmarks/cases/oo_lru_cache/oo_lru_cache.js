class OoLruNode {
  constructor(k, v) {
    this.key = k;
    this.val = v;
    this.prev = null;
    this.next = null;
  }
}

class OoLruCache {
  constructor(cap) {
    this.cap = cap;
    this.count = 0;
    this.head = null;
    this.tail = null;
    this.map = new Map();
  }
  unlink(node) {
    if (node.prev !== null) node.prev.next = node.next;
    else this.head = node.next;
    if (node.next !== null) node.next.prev = node.prev;
    else this.tail = node.prev;
    node.prev = null;
    node.next = null;
  }
  push_front(node) {
    node.prev = null;
    node.next = this.head;
    if (this.head !== null) this.head.prev = node;
    else this.tail = node;
    this.head = node;
  }
  get(k) {
    const node = this.map.get(k);
    if (node === undefined) return -1;
    if (node !== this.head) {
      this.unlink(node);
      this.push_front(node);
    }
    return node.val;
  }
  put(k, v) {
    const existing = this.map.get(k);
    if (existing !== undefined) {
      existing.val = v;
      if (existing !== this.head) {
        this.unlink(existing);
        this.push_front(existing);
      }
      return;
    }
    if (this.count === this.cap) {
      const victim = this.tail;
      this.unlink(victim);
      this.map.delete(victim.key);
      this.count = this.count - 1;
    }
    const node = new OoLruNode(k, v);
    this.push_front(node);
    this.map.set(k, node);
    this.count = this.count + 1;
  }
}

function oo_lru_cache_kernel(n) {
  const cache = new OoLruCache(8);
  let total = 0;
  for (let i = 0; i < n; i++) {
    const k = (i * 5 + (i >> 3)) & 15;
    const v = cache.get(k);
    if (v < 0) {
      const nv = (i * 13 + 7) & 1023;
      cache.put(k, nv);
      total = (total + nv) & 0x3fffffff;
    } else {
      total = (total + v * 3) & 0x3fffffff;
    }
  }
  return total;
}
