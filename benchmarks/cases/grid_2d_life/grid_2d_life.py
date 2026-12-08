def grid_2d_life_kernel(n):
    grid = [[1 if ((x * 3 + y * 5 + 1) & 3) == 0 else 0 for x in range(8)] for y in range(8)]
    nxt = [[0] * 8 for _ in range(8)]
    total = 0
    for i in range(n):
        live = 0
        for y in range(8):
            ym = (y + 7) & 7
            yp = (y + 1) & 7
            row_m = grid[ym]
            row_c = grid[y]
            row_p = grid[yp]
            out_row = nxt[y]
            for x in range(8):
                xm = (x + 7) & 7
                xp = (x + 1) & 7
                nb = (row_m[xm] + row_m[x] + row_m[xp]
                      + row_c[xm] + row_c[xp]
                      + row_p[xm] + row_p[x] + row_p[xp])
                cell = row_c[x]
                alive = 1 if (nb == 3 or (cell == 1 and nb == 2)) else 0
                out_row[x] = alive
                live += alive
        grid, nxt = nxt, grid
        if (i & 7) == 7:
            py = (i >> 3) & 7
            px = (i * 3) & 7
            grid[py][px] = 1
            grid[py][(px + 1) & 7] = 1
            grid[(py + 1) & 7][px] = 1
        total = (total + live * (i & 15) + grid[i & 7][(i * 5) & 7]) & 0x3fffffff
    return total
