function spatial_grid_kernel(n) {
  let cells, seed = 97, sum = 0;
  for (let i = 0; i < n; i++) {
    if ((i & 255) === 0) {
      cells = [];
      for (let j = 0; j < 100; j++) cells.push([]);
    }
    seed = (seed * 25173 + 13849) & 65535;
    const x = seed >> 9, y = (seed >> 2) & 127;
    const bin = 11 + (y >> 4) * 10 + (x >> 4);
    for (let row = bin - 10; row <= bin + 10; row += 10) {
      for (let j = row - 1; j <= row + 1; j++) {
        for (const pt of cells[j]) {
          const dx = x - pt.x, dy = y - pt.y;
          const d = dx * dx + dy * dy;
          if (d <= 64) sum = (sum + 65 - d) & 0x3fffffff;
        }
      }
    }
    cells[bin].push({x, y});
  }
  return sum;
}
