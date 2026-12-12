function sparse_matvec_kernel(n) {
  const offsets = [0], cols = [], weights = [], x = [];
  for (let j = 0; j < 2048; j++) x.push(((j * 47) & 255) * 0.0625);
  for (let r = 0; r < 512; r++) {
    for (let k = 0; k <= (r & 15); k++) {
      cols.push((r * 61 + k * 307) & 2047);
      weights.push((((r + k * 11) & 31) - 15) * 0.125);
    }
    offsets.push(cols.length);
  }
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const r = i & 511, shift = i >> 9;
    let dot = 0;
    for (let k = offsets[r]; k < offsets[r + 1]; k++) {
      dot += weights[k] * x[(cols[k] + shift) & 2047];
    }
    sum += dot;
  }
  return sum;
}
