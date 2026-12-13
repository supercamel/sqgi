function burst_gate_kernel(n) {
  const samples = new Array(8).fill(0);
  const keep = (value, index) => value > index + 8;
  const combine = (acc, value) => (acc * 17 + value) & 4095;
  let total = 0;
  for (let i = 0; i < n; ++i) {
    samples[i & 7] = (i & 16) ? ((total + i * 13) & 31) : 0;
    const active = samples.filter(keep);
    const code = active.reduce(combine, 23);
    total = (total + code) & 0x3fffffff;
  }
  return total;
}
