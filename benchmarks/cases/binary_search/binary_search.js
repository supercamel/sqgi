function binary_search_kernel(n) {
  const arr = new Array(64);
  for (let k = 0; k < 64; k++) arr[k] = k * 7 + (k >> 1);
  let total = 0;
  for (let i = 0; i < n; i++) {
    for (let q = 0; q < 16; q++) {
      const target = (i * 13 + q * 29) % 480;
      let lo = 0, hi = 63, found = -1;
      while (lo <= hi) {
        const mid = (lo + hi) >> 1;
        const v = arr[mid];
        if (v === target) { found = mid; break; }
        else if (v < target) lo = mid + 1;
        else hi = mid - 1;
      }
      total += found + 1;
    }
  }
  return total;
}
