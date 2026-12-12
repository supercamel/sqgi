#pragma once

BENCH_NOINLINE double heat_stencil(Int n) {
    std::vector<double> grid;
    for (Int j = 0; j < 34 * 34; ++j) grid.push_back(((j * 37) & 255) * 0.125);
    double sum = 0;
    for (Int i = 0; i < n; ++i) {
        Int row = (i & 31) + 1;
        Int start = row * 34 + 1 + ((row ^ (i >> 5)) & 1);
        for (Int p = start; p < start + 32; p += 2) {
            double v = (grid[p-1] + grid[p+1] + grid[p-34] + grid[p+34]) * 0.25;
            grid[p] = v;
            sum += v;
        }
    }
    return sum;
}
