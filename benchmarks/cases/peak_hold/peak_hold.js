class PeakSample {
  constructor(x, t) { this.level = x; this.tick = t; }
  valueAt(t) { return this.level - (t - this.tick) * 0.03125; }
}
class PeakTracker {
  constructor() { this.peak = new PeakSample(0.0, 0); }
  accept(x, t) {
    const sample = new PeakSample(x, t);
    if (sample.level > this.peak.valueAt(t)) this.peak = sample;
    return this.peak;
  }
}
function peak_hold_kernel(n) {
  const tracker = new PeakTracker();
  let held = tracker.peak, sum = 0.0;
  for (let i = 0; i < n; ++i) {
    if ((i & 63) === 0) held = tracker.peak;
    const sample = tracker.accept((((i * 53) ^ (i >> 3)) & 511) * 0.015625, i);
    sum += sample.valueAt(i) - held.valueAt(i) * 0.25;
  }
  return sum + tracker.peak.level + held.tick * 0.125;
}
