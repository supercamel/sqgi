function window_match_kernel(n) {
  let start = 209, total = 0;
  for (let i = 0; i < n; ++i) {
    const tick = ((i * 71 + 17) ^ (i >> 5)) & 255;
    const stop = (start + 45) & 255;
    const inside = (tick >= start && tick < stop) ||
                   (stop < start && (tick >= start || tick < stop));
    if (inside) total = (total + tick + 1) & 0x3fffffff;
    start = (start + (inside ? 13 : 3)) & 255;
  }
  return total + start;
}
