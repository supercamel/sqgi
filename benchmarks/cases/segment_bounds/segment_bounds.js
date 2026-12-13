class SampleRange {
  constructor() {
    this.low = 0.0;
    this.high = 0.0;
  }
  span(i) {
    const value = (((i * 137 + (i >> 3) * 53) & 1023) - 512) * 0.03125;
    let lo = this.low, hi = this.high;
    if ((i & 7) === 0) lo = hi = value;
    if (value < lo) lo = value;
    if (value > hi) hi = value;
    this.low = lo;
    this.high = hi;
    return hi - lo;
  }
}

function segment_bounds_kernel(n) {
  const state = new SampleRange();
  let total = 0.0;
  for (let i = 0; i < n; ++i) total += state.span(i);
  return total + state.low * 2.0 + state.high;
}
