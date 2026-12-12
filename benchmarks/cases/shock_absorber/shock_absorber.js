function absorbShock(level, reading) {
  if (reading < -7) return level * 0.625 + reading * 0.375;
  if (reading > 11) return level * 0.75 + reading * 0.25;
  return level * 0.875;
}
function runAbsorber(samples, n) {
  const width = samples.length;
  let level = 0.25, total = 0.0;
  for (let i = 0; i < n; ++i) {
    level = absorbShock(level, samples[i % width]);
    total += level * level;
  }
  return total + level;
}
function shock_absorber_kernel(n) {
  const samples = [];
  for (let i = 0; i < 256; ++i) samples.push(((i * 29 + (i >> 2)) & 63) - 32);
  return runAbsorber(samples, n);
}
