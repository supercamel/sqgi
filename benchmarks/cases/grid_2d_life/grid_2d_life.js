function grid_2d_life_kernel(n) {
  let grid = new Array(8);
  let nxt = new Array(8);
  for (let y = 0; y < 8; y++) {
    grid[y] = new Array(8);
    nxt[y] = new Array(8);
    for (let x = 0; x < 8; x++) {
      grid[y][x] = ((x * 3 + y * 5 + 1) & 3) === 0 ? 1 : 0;
      nxt[y][x] = 0;
    }
  }
  let total = 0;
  for (let i = 0; i < n; i++) {
    let live = 0;
    for (let y = 0; y < 8; y++) {
      const ym = (y + 7) & 7;
      const yp = (y + 1) & 7;
      const row_m = grid[ym];
      const row_c = grid[y];
      const row_p = grid[yp];
      const out_row = nxt[y];
      for (let x = 0; x < 8; x++) {
        const xm = (x + 7) & 7;
        const xp = (x + 1) & 7;
        const nb = row_m[xm] + row_m[x] + row_m[xp]
                 + row_c[xm] + row_c[xp]
                 + row_p[xm] + row_p[x] + row_p[xp];
        const cell = row_c[x];
        const alive = (nb === 3 || (cell === 1 && nb === 2)) ? 1 : 0;
        out_row[x] = alive;
        live = live + alive;
      }
    }
    const tmp = grid;
    grid = nxt;
    nxt = tmp;
    if ((i & 7) === 7) {
      const py = (i >> 3) & 7;
      const px = (i * 3) & 7;
      grid[py][px] = 1;
      grid[py][(px + 1) & 7] = 1;
      grid[(py + 1) & 7][px] = 1;
    }
    total = (total + live * (i & 15) + grid[i & 7][(i * 5) & 7]) & 0x3fffffff;
  }
  return total;
}
