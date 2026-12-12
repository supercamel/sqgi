function scoreCycle(count, period) {
  let score = 0;
  for (let i = 0; i < count; ++i) {
    const offset = (i - 17) % period;
    score = (score + offset * ((i & 7) + 1)) & 0x3fffffff;
  }
  return score;
}
function cycle_offsets_kernel(n) {
  const first = Math.floor(n / 2);
  return scoreCycle(first, 128) + scoreCycle(n - first, 131);
}
