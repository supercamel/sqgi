class DriftMonitor {
  constructor() { this.offset = null; this.previous = 0; this.variation = 0; }
  observeDrift(raw) {
    let corrected = this.previous;
    if (this.offset !== null) corrected = raw - this.offset;
    const delta = corrected - this.previous;
    this.previous = corrected;
    this.variation += (delta * delta - this.variation) * 0.125;
    return this.variation + corrected * 0.25;
  }
}

function drift_monitor_kernel(n) {
  const monitor = new DriftMonitor();
  let total = 0;
  for (let i = 0; i < n; ++i) {
    if ((i & 31) === 0) monitor.offset = (i & 64) ? null : (i & 128) * 0.00390625;
    total += monitor.observeDrift(((i * 19 & 127) - 64) * 0.03125);
  }
  return total + monitor.previous;
}
