function array_higher_order_kernel(n) {
  const data = new Array(16);
  for (let k = 0; k < 16; k++) data[k] = k * 4 + (k & 1) * 3 + 2;
  const pred = (val, idx) => ((val + idx) & 1) === 0;
  const xform = (val) => val * 3 + 1;
  const accum = (prev, cur) => (prev + cur) & 0x3fffffff;
  let total = 0;
  for (let i = 0; i < n; i++) {
    data[i & 15] = (i * 17 + 8) & 127;
    const filtered = data.filter(pred);
    const mapped = filtered.map(xform);
    const s = mapped.reduce(accum, 0);
    total = (total + s) & 0x3fffffff;
  }
  return total;
}
