class HotPage {
  constructor(k) { this.count = k; }
  touch(i) {
    this.count = (this.count + i) & 65535;
    return this.count;
  }
}

class PageCache {
  constructor() {
    this.front = new HotPage(7);
    this.middle = new HotPage(13);
    this.back = new HotPage(29);
    this.bookmark = this.middle;
  }
  hit(i) {
    const key = (i ^ (i >> 3)) & 7;
    if (key >= 4) {
      const page = this.back;
      this.back = this.middle;
      this.middle = this.front;
      this.front = page;
    } else if (key >= 2) {
      const page = this.middle;
      this.middle = this.front;
      this.front = page;
    }
    const value = this.front.touch(key + 1);
    if (key === 0) this.bookmark = this.back;
    return value + this.bookmark.count;
  }
}

function visitPages(cache, n) {
  let score = 0;
  for (let i = 0; i < n; ++i)
    score = (score + cache.hit(i)) & 0x3fffffff;
  return score;
}

function hot_pages_kernel(n) {
  const cache = new PageCache();
  const score = visitPages(cache, n);
  return score + cache.front.count + 3 * cache.middle.count + 5 * cache.back.count + 7 * cache.bookmark.count;
}
