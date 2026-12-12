function persist_lru_cache_setup() { return OoLruCache(16) }
function persist_lru_cache_step(cache, i) {
    local k = (i * 5 + (i >> 3)) & 31
    local v = cache.get(k)
    if (v < 0) {
        local nv = (i * 13 + 7) & 1023
        cache.put(k, nv)
        return nv
    }
    return (v * 3) & 0x3fffffff
}
