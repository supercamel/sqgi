function rolling_power_kernel(n) {
  const ring = new Array(128).fill(0.0);
  let power = 0.0, total = 0.0;
  for (let i = 0; i < n; ++i) {
    const k = i & 127;
    const sample = ((((i * 71) ^ (i >> 4)) & 511) - 256) * 0.015625;
    power -= ring[k];
    ring[k] = sample * sample;
    power += ring[k];
    total += power * ((i & 3) + 1);
  }
  return total + power;
}
