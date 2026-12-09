class PersistLruNode {
  constructor(k, v) { this.key = k; this.val = v; this.prev = null; this.next = null; }
}

class PersistLruCache {
  constructor(cap) { this.cap = cap; this.count = 0; this.head = null; this.tail = null; this.map = new Map(); }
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
    const node = new PersistLruNode(k, v);
    this.push_front(node);
    this.map.set(k, node);
    this.count = this.count + 1;
  }
}

function persist_lru_cache_setup() { return new PersistLruCache(16); }
function persist_lru_cache_step(cache, i) {
  const k = (i * 5 + (i >> 3)) & 31;
  const v = cache.get(k);
  if (v < 0) {
    const nv = (i * 13 + 7) & 1023;
    cache.put(k, nv);
    return nv;
  }
  return (v * 3) & 0x3fffffff;
}
globalThis.persist_lru_cache_setup = persist_lru_cache_setup;
globalThis.persist_lru_cache_step = persist_lru_cache_step;
