class SensorFilter {
  constructor(gain) { this.gain = gain; this.average = 0; this.deviation = 0; }
  observe(x) {
    const delta = x - this.average;
    this.average += delta * this.gain;
    this.deviation += (Math.abs(delta) - this.deviation) * 0.125;
    return this.average + this.deviation * 0.5;
  }
}
class SensorRack {
  constructor() { this.channels = [new SensorFilter(0.125), new SensorFilter(0.25), new SensorFilter(0.5)]; }
  scanChannels(x) {
    let total = 0;
    for (const filter of this.channels) total += filter.observe(x);
    return total / this.channels.length;
  }
}

function sensor_bank_kernel(n) {
  const rack = new SensorRack();
  const extra = new SensorFilter(0.0625);
  let total = 0;
  for (let i = 0; i < n; ++i) {
    if ((i & 255) === 128) rack.channels.push(extra);
    if ((i & 255) === 255) rack.channels.pop();
    total += rack.scanChannels((i * 17 & 255) / 32);
  }
  return total;
}
