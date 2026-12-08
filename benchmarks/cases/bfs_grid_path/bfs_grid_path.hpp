#pragma once

BENCH_NOINLINE Int bfs_grid_path(Int n) {
    Int dist[64], queue[64];
    Int total = 0;
    for (Int iter = 0; iter < n; ++iter) {
        for (int k = 0; k < 64; ++k) dist[k] = -1;
        int wall_row = 1 + static_cast<int>(iter % 6);
        int gap_col = static_cast<int>((iter * 3) & 7);
        for (int c = 0; c < 8; ++c) {
            if (c != gap_col) dist[wall_row * 8 + c] = -2;
        }
        dist[0] = 0;
        queue[0] = 0;
        int head = 0, tail = 1;
        while (head < tail) {
            int cur = static_cast<int>(queue[head++]);
            if (cur == 63) break;
            Int d = dist[cur] + 1;
            int r = cur >> 3;
            int c = cur & 7;
            if (r > 0 && dist[cur - 8] == -1) { dist[cur - 8] = d; queue[tail++] = cur - 8; }
            if (r < 7 && dist[cur + 8] == -1) { dist[cur + 8] = d; queue[tail++] = cur + 8; }
            if (c > 0 && dist[cur - 1] == -1) { dist[cur - 1] = d; queue[tail++] = cur - 1; }
            if (c < 7 && dist[cur + 1] == -1) { dist[cur + 1] = d; queue[tail++] = cur + 1; }
        }
        total += dist[63];
    }
    return total;
}
