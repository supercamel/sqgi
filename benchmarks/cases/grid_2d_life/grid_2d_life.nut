function grid_2d_life_kernel(n) {
    local grid = array(8, null)
    local nxt = array(8, null)
    for (local y = 0; y < 8; y++) {
        grid[y] = array(8, 0)
        nxt[y] = array(8, 0)
        for (local x = 0; x < 8; x++) {
            grid[y][x] = ((x * 3 + y * 5 + 1) & 3) == 0 ? 1 : 0
        }
    }
    local total = 0
    for (local i = 0; i < n; i++) {
        local live = 0
        for (local y = 0; y < 8; y++) {
            local ym = (y + 7) & 7
            local yp = (y + 1) & 7
            local row_m = grid[ym]
            local row_c = grid[y]
            local row_p = grid[yp]
            local out_row = nxt[y]
            for (local x = 0; x < 8; x++) {
                local xm = (x + 7) & 7
                local xp = (x + 1) & 7
                local nb = row_m[xm] + row_m[x] + row_m[xp]
                         + row_c[xm] + row_c[xp]
                         + row_p[xm] + row_p[x] + row_p[xp]
                local cell = row_c[x]
                local alive = (nb == 3 || (cell == 1 && nb == 2)) ? 1 : 0
                out_row[x] = alive
                live = live + alive
            }
        }
        local tmp = grid
        grid = nxt
        nxt = tmp
        if ((i & 7) == 7) {
            local py = (i >> 3) & 7
            local px = (i * 3) & 7
            grid[py][px] = 1
            grid[py][(px + 1) & 7] = 1
            grid[(py + 1) & 7][px] = 1
        }
        total = (total + live * (i & 15) + grid[i & 7][(i * 5) & 7]) & 0x3fffffff
    }
    return total
}
