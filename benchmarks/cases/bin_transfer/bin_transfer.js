function transferUnits(bins, n) {
  let total = 0;
  for (let i = 0; i < n; ++i) {
    const a = bins[i & 15], b = bins[(i >> 2) & 15];
    const units = (a.stock >> 3) & 7;
    a.stock -= units;
    b.stock += units;
    total = (total + a.stock * 7 + b.stock) & 0x3fffffff;
  }
  return total;
}

function bin_transfer_kernel(n) {
  const bins = [];
  for (let k = 0; k < 16; ++k) bins.push({stock: k * 13 + 41});
  bins[13] = bins[2];
  let score = transferUnits(bins, n);
  for (let k = 0; k < bins.length; ++k) score += (k + 1) * bins[k].stock;
  return score;
}
