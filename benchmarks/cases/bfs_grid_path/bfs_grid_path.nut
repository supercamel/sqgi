function bfs_grid_path_kernel(n) {
    local dist = array(64, -1)
    local queue = array(64, 0)
    local total = 0
    for (local iter = 0; iter < n; iter++) {
        for (local k = 0; k < 64; k++) dist[k] = -1
        local wall_row = 1 + (iter % 6)
        local gap_col = (iter * 3) & 7
        for (local c = 0; c < 8; c++) {
            if (c != gap_col) dist[wall_row * 8 + c] = -2
        }
        dist[0] = 0
        queue[0] = 0
        local head = 0, tail = 1
        while (head < tail) {
            local cur = queue[head]
            head++
            if (cur == 63) break
            local d = dist[cur] + 1
            local r = cur >> 3
            local c = cur & 7
            if (r > 0 && dist[cur - 8] == -1) { dist[cur - 8] = d; queue[tail] = cur - 8; tail++ }
            if (r < 7 && dist[cur + 8] == -1) { dist[cur + 8] = d; queue[tail] = cur + 8; tail++ }
            if (c > 0 && dist[cur - 1] == -1) { dist[cur - 1] = d; queue[tail] = cur - 1; tail++ }
            if (c < 7 && dist[cur + 1] == -1) { dist[cur + 1] = d; queue[tail] = cur + 1; tail++ }
        }
        total += dist[63]
    }
    return total
}
