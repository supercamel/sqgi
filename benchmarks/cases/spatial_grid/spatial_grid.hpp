#pragma once

BENCH_NOINLINE Int spatial_grid(Int n) {
    struct Point { Int x, y; };
    std::vector<std::vector<Point>> cells;
    Int seed = 97, sum = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 255) == 0) cells = std::vector<std::vector<Point>>(100);
        seed = (seed * 25173 + 13849) & 65535;
        Int x = seed >> 9, y = (seed >> 2) & 127;
        Int bin = 11 + (y >> 4) * 10 + (x >> 4);
        for (Int row = bin - 10; row <= bin + 10; row += 10) {
            for (Int j = row - 1; j <= row + 1; ++j) {
                for (const auto &pt : cells[j]) {
                    Int dx = x - pt.x, dy = y - pt.y;
                    Int d = dx * dx + dy * dy;
                    if (d <= 64) sum = (sum + 65 - d) & 0x3fffffff;
                }
            }
        }
        cells[bin].push_back({x, y});
    }
    return sum;
}
