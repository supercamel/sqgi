function interval_bins_kernel(n) {
  let total = 0.0;
  for (let i = 0; i < n; ++i) {
    const center = ((i * 67 & 2047) - 1024) * 0.03125;
    const radius = Math.sqrt(Math.abs(center) + 0.5);
    const lo = Math.floor(center - radius);
    const hi = Math.ceil(center + radius);
    total += (hi - lo) + lo * 0.125;
  }
  return total;
}
