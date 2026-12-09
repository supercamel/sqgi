function array_higher_order_kernel(n) {
    local data = array(16, 0)
    for (local k = 0; k < 16; k++) data[k] = k * 4 + (k & 1) * 3 + 2
    local pred = function(idx, val) { return ((val + idx) & 1) == 0 }
    local xform = function(val) { return val * 3 + 1 }
    local accum = function(prev, cur) { return (prev + cur) & 0x3fffffff }
    local total = 0
    for (local i = 0; i < n; i++) {
        data[i & 15] = (i * 17 + 8) & 127
        local filtered = data.filter(pred)
        local mapped = filtered.map(xform)
        local s = mapped.reduce(accum, 0)
        total = (total + s) & 0x3fffffff
    }
    return total
}
