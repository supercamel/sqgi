function closure_event_bus_kernel(n) {
    local c0 = 1
    local c1 = 5
    local c2 = 13
    local c3 = 29
    local handlers = [
        function(v) { c0 = (c0 + v * 3) & 0x3fffffff; return c0 },
        function(v) { c1 = (c1 ^ (v * 7 + 1)) & 0x3fffffff; return c1 },
        function(v) { c2 = (c2 + ((v + 11) >> 1)) & 0x3fffffff; return c2 },
        function(v) { c3 = (c3 + v * v + 1) & 0x3fffffff; return c3 }
    ]
    local total = 0
    for (local i = 0; i < n; i++) {
        local h1 = handlers[i & 3]
        local h2 = handlers[(i * 3 + 1) & 3]
        total = (total + h1(i & 63) + h2((i >> 2) & 31)) & 0x3fffffff
    }
    return total
}
