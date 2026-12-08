#pragma once
#include <vector>

BENCH_NOINLINE Int grid_2d_life(Int n) {
    std::vector<std::vector<Int>> grid(8, std::vector<Int>(8, 0));
    std::vector<std::vector<Int>> nxt(8, std::vector<Int>(8, 0));
    for (Int y = 0; y < 8; ++y) {
        for (Int x = 0; x < 8; ++x) {
            grid[static_cast<size_t>(y)][static_cast<size_t>(x)] = ((x * 3 + y * 5 + 1) & 3) == 0 ? 1 : 0;
        }
    }
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int live = 0;
        for (Int y = 0; y < 8; ++y) {
            size_t ym = static_cast<size_t>((y + 7) & 7);
            size_t yp = static_cast<size_t>((y + 1) & 7);
            const auto &row_m = grid[ym];
            const auto &row_c = grid[static_cast<size_t>(y)];
            const auto &row_p = grid[yp];
            auto &out_row = nxt[static_cast<size_t>(y)];
            for (Int x = 0; x < 8; ++x) {
                size_t xm = static_cast<size_t>((x + 7) & 7);
                size_t xp = static_cast<size_t>((x + 1) & 7);
                size_t xc = static_cast<size_t>(x);
                Int nb = row_m[xm] + row_m[xc] + row_m[xp]
                       + row_c[xm] + row_c[xp]
                       + row_p[xm] + row_p[xc] + row_p[xp];
                Int cell = row_c[xc];
                Int alive = (nb == 3 || (cell == 1 && nb == 2)) ? 1 : 0;
                out_row[xc] = alive;
                live += alive;
            }
        }
        grid.swap(nxt);
        if ((i & 7) == 7) {
            size_t py = static_cast<size_t>((i >> 3) & 7);
            size_t px = static_cast<size_t>((i * 3) & 7);
            grid[py][px] = 1;
            grid[py][(px + 1) & 7] = 1;
            grid[(py + 1) & 7][px] = 1;
        }
        total = (total + live * (i & 15) + grid[static_cast<size_t>(i & 7)][static_cast<size_t>((i * 5) & 7)]) & 0x3fffffff;
    }
    return total;
}
