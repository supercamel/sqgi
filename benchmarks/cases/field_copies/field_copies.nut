function field_copies_kernel(n) {
    local cache = {id = [1, 4], title = [2, 16], year = [3, 2]}
    local names = ["id", "year", "title", "other"]
    local copyField = function(key) {
        if (key in cache) return clone cache[key]
        return [0, 1]
    }
    local total = 0
    for (local i = 0; i < n; ++i) {
        if ((i & 31) == 0) cache.title = [2, 8 + (i & 63)]
        local field = copyField(names[i & 3])
        field[1] += i & 7
        total = (total * 31 + field[0] + field[1] * 3 + cache.title[1]) & 65535
    }
    return total
}
