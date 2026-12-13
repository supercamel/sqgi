function station_totals_kernel(n) {
  const stations = new Map();
  for (let i = 0; i < n; ++i) {
    const id = (i * 29) % 113;
    if (!stations.has(id)) stations.set(id, [0, 0]);
    const row = stations.get(id);
    row[0] += 1;
    row[1] += (i * 17) % 61 - 30;
  }
  let total = 0;
  for (let id = 0; id < 113; ++id) {
    if (stations.has(id)) {
      const row = stations.get(id);
      total += (id + 1) * (31 * row[0] + row[1]);
    }
  }
  return total;
}
