function heat_stencil_kernel(n) {
  const grid = [];
  for (let j = 0; j < 34 * 34; j++) grid.push(((j * 37) & 255) * 0.125);
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const row = (i & 31) + 1;
    const start = row * 34 + 1 + ((row ^ (i >> 5)) & 1);
    for (let p = start; p < start + 32; p += 2) {
      const v = (grid[p-1] + grid[p+1] + grid[p-34] + grid[p+34]) * 0.25;
      grid[p] = v;
      sum += v;
    }
  }
  return sum;
}
