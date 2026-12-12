function persist_lru_cache_setup() { return new OoLruCache(16); }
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
