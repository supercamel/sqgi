class BatchMeter {
  constructor(seed) { this.value = seed; }
  push(x) { this.value = (this.value * 5 + x) & 65535; }
}
class MeterPort {
  constructor(meter) { this.meter = meter; }
  send(x) { this.meter.push(x); }
}

function pollMeters(a, b, n) {
  let total = 0;
  for (let i = 0; i < n; ++i) {
    a.send(i & 31);
    b.send((i >> 3) & 7);
    total = (total + a.meter.value * 3 + b.meter.value) & 0x3fffffff;
  }
  return total;
}

function shared_meters_kernel(n) {
  const x = new BatchMeter(7), y = new BatchMeter(31);
  const a = new MeterPort(x), b = new MeterPort(y);
  const half = n >> 1;
  const first = pollMeters(a, b, half);
  b.meter = x;
  return (first + pollMeters(a, b, n - half) + x.value + 7 * y.value) & 0x3fffffff;
}
