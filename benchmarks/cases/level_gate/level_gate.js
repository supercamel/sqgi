class LevelGate {
  constructor() { this.gain = 0.0; this.held = 0; }
  filter(x) {
    if (x >= 0.875) {
      this.gain = 1.0;
      this.held = 3;
    } else if (this.held > 0) {
      this.held -= 1;
    } else {
      this.gain *= 0.75;
    }
    return x * this.gain + this.held * 0.0625;
  }
}
function level_gate_kernel(n) {
  const channels = [new LevelGate(), new LevelGate(), new LevelGate(), new LevelGate()];
  let sum = 0.0;
  for (let i = 0; i < n; ++i) {
    const x = ((i * 37) & 255) * 0.00390625;
    sum += channels[(i ^ (i >> 4)) & 3].filter(x);
  }
  return sum + channels[0].gain + channels[2].held;
}
