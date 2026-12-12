class SignalGain {
  constructor(factor) { this.factor = factor; }
  apply(x) { return (x * this.factor) & 65535; }
}
class SignalFold {
  constructor(mask) { this.mask = mask; }
  apply(x) { return x ^ (x >> 5) ^ this.mask; }
}
class SignalStage {
  constructor(a, b) { this.first = a; this.second = b; }
  process(x) { return this.second.apply(this.first.apply(x)); }
}

function mixSignals(a, b, n) {
  let total = 0;
  for (let i = 0; i < n; ++i) {
    const sample = (i * 31) & 65535;
    total = (total + (a.process(sample) ^ b.process(sample))) & 0x3fffffff;
  }
  return total;
}

function signal_path_kernel(n) {
  const gain = new SignalGain(13), fold = new SignalFold(217);
  return mixSignals(new SignalStage(gain, fold), new SignalStage(fold, gain), n);
}
