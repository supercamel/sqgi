function hash_table_churn_kernel(n) {
  const keys = ['k0', 'k1', 'k2', 'k3', 'k4', 'k5', 'k6', 'k7'];
  const tbl = new Map();
  let total = 0;
  for (let i = 0; i < n; i++) {
    for (let k = 0; k < 8; k++) {
      const key = keys[(i + k) & 7];
      tbl.set(key, i + k * 3);
    }
    for (let k = 0; k < 4; k++) {
      const key = keys[(i + k * 2) & 7];
      if (tbl.has(key)) {
        total += tbl.get(key);
        tbl.delete(key);
      }
    }
    total += tbl.size;
  }
  return total;
}
