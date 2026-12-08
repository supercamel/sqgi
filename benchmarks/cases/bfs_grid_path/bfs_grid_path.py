def bfs_grid_path_kernel(n):
    dist = [-1] * 64
    queue = [0] * 64
    total = 0
    for iter_ in range(n):
        for k in range(64):
            dist[k] = -1
        wall_row = 1 + (iter_ % 6)
        gap_col = (iter_ * 3) & 7
        for c in range(8):
            if c != gap_col:
                dist[wall_row * 8 + c] = -2
        dist[0] = 0
        queue[0] = 0
        head = 0
        tail = 1
        while head < tail:
            cur = queue[head]
            head += 1
            if cur == 63:
                break
            d = dist[cur] + 1
            r = cur >> 3
            c = cur & 7
            if r > 0 and dist[cur - 8] == -1:
                dist[cur - 8] = d
                queue[tail] = cur - 8
                tail += 1
            if r < 7 and dist[cur + 8] == -1:
                dist[cur + 8] = d
                queue[tail] = cur + 8
                tail += 1
            if c > 0 and dist[cur - 1] == -1:
                dist[cur - 1] = d
                queue[tail] = cur - 1
                tail += 1
            if c < 7 and dist[cur + 1] == -1:
                dist[cur + 1] = d
                queue[tail] = cur + 1
                tail += 1
        total += dist[63]
    return total
