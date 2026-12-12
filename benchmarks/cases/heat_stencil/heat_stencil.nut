function heat_stencil_kernel(n) {
    // Red-black relaxation, one interior row at a time with fixed edges.
    local grid = []
    for (local j = 0; j < 34 * 34; j++) grid.append(((j * 37) & 255) * 0.125)
    local sum = 0.0
    for (local i = 0; i < n; i++) {
        local row = (i & 31) + 1
        local start = row * 34 + 1 + ((row ^ (i >> 5)) & 1)
        for (local p = start; p < start + 32; p += 2) {
            local v = (grid[p-1] + grid[p+1] + grid[p-34] + grid[p+34]) * 0.25
            grid[p] = v
            sum += v
        }
    }
    return sum
}
