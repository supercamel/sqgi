function bfs_grid_path_kernel(n) {
  const dist = new Array(64);
  const queue = new Array(64);
  let total = 0;
  for (let iter = 0; iter < n; iter++) {
    for (let k = 0; k < 64; k++) dist[k] = -1;
    const wall_row = 1 + (iter % 6);
    const gap_col = (iter * 3) & 7;
    for (let c = 0; c < 8; c++) {
      if (c !== gap_col) dist[wall_row * 8 + c] = -2;
    }
    dist[0] = 0;
    queue[0] = 0;
    let head = 0, tail = 1;
    while (head < tail) {
      const cur = queue[head++];
      if (cur === 63) break;
      const d = dist[cur] + 1;
      const r = cur >> 3;
      const c = cur & 7;
      if (r > 0 && dist[cur - 8] === -1) { dist[cur - 8] = d; queue[tail++] = cur - 8; }
      if (r < 7 && dist[cur + 8] === -1) { dist[cur + 8] = d; queue[tail++] = cur + 8; }
      if (c > 0 && dist[cur - 1] === -1) { dist[cur - 1] = d; queue[tail++] = cur - 1; }
      if (c < 7 && dist[cur + 1] === -1) { dist[cur + 1] = d; queue[tail++] = cur + 1; }
    }
    total += dist[63];
  }
  return total;
}
