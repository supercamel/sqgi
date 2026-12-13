class SensorGate {
  constructor() { this.limit = 0; this.reset = -9; }
  sample(value) {
    if (value >= this.limit) return value;
    return this.reset;
  }
}

function filterSensor(gate, n) {
  let sum = 0;
  for (let i = 0; i < n; ++i) {
    const x = ((i * 13) & 127) - 64;
    const y = gate.sample(x);
    gate.limit = ((y * 3 + i) & 63) - 32;
    sum = (sum + y) & 0x3fffffff;
  }
  return sum;
}

function sensor_gate_kernel(n) {
  return filterSensor(new SensorGate(), n);
}
