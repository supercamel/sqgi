function spatial_grid_kernel(n) {
    // Batches of 256 points. Probe a padded 8x8 grid for prior neighbours.
    local cells = []
    local seed = 97
    local sum = 0
    for (local i = 0; i < n; i++) {
        if ((i & 255) == 0) {
            cells = []
            for (local j = 0; j < 100; j++) cells.append([])
        }
        seed = (seed * 25173 + 13849) & 65535
        local x = seed >> 9
        local y = (seed >> 2) & 127
        local bin = 11 + (y >> 4) * 10 + (x >> 4)
        for (local row = bin - 10; row <= bin + 10; row += 10) {
            for (local j = row - 1; j <= row + 1; j++) {
                foreach (pt in cells[j]) {
                    local dx = x - pt.x
                    local dy = y - pt.y
                    local d = dx * dx + dy * dy
                    if (d <= 64) sum = (sum + 65 - d) & 0x3fffffff
                }
            }
        }
        cells[bin].append({x=x, y=y})
    }
    return sum
}
